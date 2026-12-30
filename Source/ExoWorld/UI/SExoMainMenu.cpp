// ExoWorld UI — full-screen main menu / pause overlay widget (custom painted SLeafWidget).
// Pages: Root (logo + Continue/Load/Network/Settings/Character/Exit), Saves, Settings (Graphics/Sound/Controls/
// Network/Interface), Network (host new world / host a saved local world / join), Character (name + accent), Pause
// (Stage 5.6: + «Открыть мир для сети» / LAN status pill). The live 3D world is the backdrop
// (UExoUISubsystem owns the drifting menu camera); everything is drawn with the ExoUI design system.
#include "CoreMinimal.h"

#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "GameFramework/GameStateBase.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "Stage4/ExoProfileComponent.h"
#include "UI/ExoLocalization.h"
#include "UI/ExoUIStyle.h"
#include "UI/ExoUISubsystem.h"
#include "UI/ExoUIWidgets.h"
#include "Brushes/SlateImageBrush.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Clipping.h"
#include "Rendering/DrawElements.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SLeafWidget.h"

#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Gameplay/ExoGameMode.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "World/ExoWorldManager.h"

// ============================================================================ QA hooks (harmless debug cvars, default off)
// Driven by the Exo.UI.QAScript deferred script (ops: sliderdrag, settingsaction) or the dev console. They only feed the
// Settings page through the same code paths as real mouse input (slider track math + Apply / Reset button handlers)
// and are never read by gameplay code.
static FString GExoUIQASliderDrag;
static FAutoConsoleVariableRef CVarExoUIQASliderDrag(
	TEXT("Exo.UI.QASliderDrag"), GExoUIQASliderDrag,
	TEXT("ExoWorld UI QA: '<sliderId>:<0..1>' simulates dragging a Settings slider to that track position (0 View distance, 1 FOV, 2 Volume, 3 Mouse sensitivity, 4 Resolution scale (screen percentage), 5 Far terrain distance, 6 Grass & shrubs density)."),
	ECVF_Cheat);
static FString GExoUIQASettingsAction;
static FAutoConsoleVariableRef CVarExoUIQASettingsAction(
	TEXT("Exo.UI.QASettingsAction"), GExoUIQASettingsAction,
	TEXT("ExoWorld UI QA: 'apply' | 'reset' | 'minimum' triggers the Settings page Apply / Reset / «Минимум (слабый ПК)» handler once per value change."),
	ECVF_Cheat);

// Named namespace (not anonymous) so unity builds never collide with the other UI translation units' helpers.
namespace ExoMainMenuPrivate
{
	// ============================================================================ layout / drawing context
	struct FCtx
	{
		FSlateWindowElementList& Out;
		const FGeometry& Geo;
		float S;
		float W;
		float H;
		int32 Layer;
	};

	FORCEINLINE FLinearColor MulA(const FLinearColor& C, float A)
	{
		return FLinearColor(C.R, C.G, C.B, C.A * A);
	}

	FORCEINLINE FLinearColor MixC(const FLinearColor& A, const FLinearColor& B, float T)
	{
		return FLinearColor(A.R + (B.R - A.R) * T, A.G + (B.G - A.G) * T, A.B + (B.B - A.B) * T, A.A + (B.A - A.A) * T);
	}

	FORCEINLINE FLinearColor WhiteA(float A)
	{
		return FLinearColor(1.0f, 1.0f, 1.0f, A);
	}

	FORCEINLINE FLinearColor BlackA(float A)
	{
		return FLinearColor(0.0f, 0.0f, 0.0f, A);
	}

	void DlgRect(const FCtx& C, float X, float Y, float Wd, float Ht, const FLinearColor& Col)
	{
		ExoUI::DrawRect(C.Out, C.Layer, C.Geo, FVector2D(X, Y), FVector2D(Wd, Ht), Col);
	}

	void DlgRound(const FCtx& C, float X, float Y, float Wd, float Ht, float R, const FLinearColor& Fill,
		const FLinearColor& Border = FLinearColor::Transparent, float BorderW = 0.0f)
	{
		ExoUI::DrawRounded(C.Out, C.Layer, C.Geo, FVector2D(X, Y), FVector2D(Wd, Ht), R, Fill, Border, BorderW);
	}

	void DlgShadow(const FCtx& C, float X, float Y, float Wd, float Ht, float R, float Spread, float Alpha)
	{
		ExoUI::DrawShadow(C.Out, C.Layer, C.Geo, FVector2D(X, Y), FVector2D(Wd, Ht), R, Spread, Alpha);
	}

	void DlgGrad(const FCtx& C, float X, float Y, float Wd, float Ht, const FLinearColor& A, const FLinearColor& B, bool bVertical, float R = 0.0f)
	{
		ExoUI::DrawGradient(C.Out, C.Layer, C.Geo, FVector2D(X, Y), FVector2D(Wd, Ht), A, B, bVertical, R);
	}

	void DlgLine(const FCtx& C, float X0, float Y0, float X1, float Y1, const FLinearColor& Col, float Thick)
	{
		ExoUI::DrawLine(C.Out, C.Layer, C.Geo, FVector2D(X0, Y0), FVector2D(X1, Y1), Col, Thick);
	}

	void DlgCircle(const FCtx& C, float CX, float CY, float R, const FLinearColor& Fill, const FLinearColor& Border = FLinearColor::Transparent, float BorderW = 0.0f)
	{
		ExoUI::DrawCircle(C.Out, C.Layer, C.Geo, FVector2D(CX, CY), R, Fill, Border, BorderW);
	}

	void DlgIcon(const FCtx& C, float CX, float CY, float Size, const TCHAR* Id, const FLinearColor& Col, float Thickness)
	{
		ExoUI::DrawIcon(C.Out, C.Layer, C.Geo, FVector2D(CX, CY), Size, FName(Id), Col, Thickness);
	}

	float DlgTextW(const FString& T, float Px, bool bBold)
	{
		return static_cast<float>(ExoUI::MeasureText(T, Px, bBold).X);
	}

	float DlgLineH(float Px, bool bBold)
	{
		// Height of a typical line box (capitals + descender) for vertical centering.
		return static_cast<float>(ExoUI::MeasureText(TEXT("Йg"), Px, bBold).Y);
	}

	void DlgText(const FCtx& C, float X, float Y, float Px, const FString& T, const FLinearColor& Col, bool bBold = false, float Align = 0.0f, bool bShadow = false)
	{
		ExoUI::DrawText(C.Out, C.Layer, C.Geo, FVector2D(X, Y), T, Px, Col, bBold, Align, bShadow);
	}

	/** Draws text vertically centered on CenterY. X is the left / center / right anchor according to Align. */
	void DlgTextMid(const FCtx& C, float X, float CenterY, float Px, const FString& T, const FLinearColor& Col, bool bBold = false, float Align = 0.0f, bool bShadow = false)
	{
		const float Hh = DlgLineH(Px, bBold);
		ExoUI::DrawText(C.Out, C.Layer, C.Geo, FVector2D(X, CenterY - Hh * 0.5f), T, Px, Col, bBold, Align, bShadow);
	}

	FString FormatBytes(int64 Bytes)
	{
		if (Bytes >= 1024LL * 1024LL * 1024LL)
		{
			return FString::Printf(TEXT("%.2f GB"), static_cast<double>(Bytes) / (1024.0 * 1024.0 * 1024.0));
		}
		if (Bytes >= 1024LL * 1024LL)
		{
			return FString::Printf(TEXT("%.1f MB"), static_cast<double>(Bytes) / (1024.0 * 1024.0));
		}
		if (Bytes >= 1024LL)
		{
			return FString::Printf(TEXT("%.0f KB"), static_cast<double>(Bytes) / 1024.0);
		}
		return FString::Printf(TEXT("%lld B"), static_cast<long long>(Bytes));
	}

	// ============================================================================ procedural landscape thumbnails (saved worlds)
	constexpr int32 GThumbW = 256;
	constexpr int32 GThumbH = 144;
	constexpr int32 GThumbCount = 4;

	struct FThumbPalette
	{
		FLinearColor SkyTop, SkyHorizon, Sun, FarLight, FarDark, Near, Water, Ground;
		float SunU, SunV;
		float Phase;
	};

	struct FThumbState
	{
		TStrongObjectPtr<UTexture2D> Texture;
		FSlateBrush Brush;
		bool bBuilt = false;
	};

	FThumbState& GetThumbState()
	{
		static FThumbState* State = new FThumbState();
		return *State;
	}

	FORCEINLINE float SmoothStep(float A, float B, float X)
	{
		const float T = FMath::Clamp((X - A) / (B - A), 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	}

	FORCEINLINE float Ridge1(float U, float Phase)
	{
		return 0.5f + 0.30f * FMath::Sin(U * 9.0f + Phase) + 0.17f * FMath::Sin(U * 21.0f + Phase * 2.1f) + 0.07f * FMath::Sin(U * 47.0f + Phase * 3.7f);
	}

	FORCEINLINE float Ridge2(float U, float Phase)
	{
		return 0.5f + 0.34f * FMath::Sin(U * 6.1f + Phase * 1.3f + 1.0f) + 0.20f * FMath::Sin(U * 16.0f + Phase * 0.7f) + 0.06f * FMath::Sin(U * 39.0f + Phase);
	}

	void BuildThumbs(FThumbState& S)
	{
		if (S.bBuilt)
		{
			return;
		}
		S.bBuilt = true;

		const FThumbPalette Pals[GThumbCount] = {
			// 0 — golden sunset over a lake
			{ FLinearColor(0.13f, 0.22f, 0.44f), FLinearColor(0.99f, 0.60f, 0.33f), FLinearColor(1.0f, 0.88f, 0.62f), FLinearColor(0.62f, 0.50f, 0.56f), FLinearColor(0.27f, 0.27f, 0.42f), FLinearColor(0.10f, 0.15f, 0.22f), FLinearColor(0.20f, 0.34f, 0.55f), FLinearColor(0.07f, 0.11f, 0.10f), 0.70f, 0.40f, 0.4f },
			// 1 — clear day, green valley
			{ FLinearColor(0.13f, 0.38f, 0.76f), FLinearColor(0.74f, 0.87f, 0.96f), FLinearColor(1.0f, 0.97f, 0.85f), FLinearColor(0.80f, 0.86f, 0.94f), FLinearColor(0.36f, 0.48f, 0.64f), FLinearColor(0.16f, 0.34f, 0.28f), FLinearColor(0.18f, 0.48f, 0.74f), FLinearColor(0.10f, 0.28f, 0.14f), 0.22f, 0.24f, 2.2f },
			// 2 — violet dusk
			{ FLinearColor(0.08f, 0.09f, 0.28f), FLinearColor(0.82f, 0.40f, 0.52f), FLinearColor(1.0f, 0.72f, 0.52f), FLinearColor(0.52f, 0.40f, 0.62f), FLinearColor(0.24f, 0.20f, 0.42f), FLinearColor(0.09f, 0.09f, 0.20f), FLinearColor(0.20f, 0.20f, 0.44f), FLinearColor(0.05f, 0.06f, 0.10f), 0.30f, 0.46f, 4.1f },
			// 3 — teal dawn
			{ FLinearColor(0.06f, 0.24f, 0.36f), FLinearColor(0.92f, 0.80f, 0.54f), FLinearColor(1.0f, 0.94f, 0.72f), FLinearColor(0.62f, 0.72f, 0.70f), FLinearColor(0.22f, 0.40f, 0.46f), FLinearColor(0.08f, 0.22f, 0.24f), FLinearColor(0.12f, 0.40f, 0.46f), FLinearColor(0.05f, 0.14f, 0.12f), 0.62f, 0.45f, 5.6f },
		};

		TArray<uint8> Pixels;
		Pixels.SetNumZeroed(GThumbW * GThumbCount * GThumbH * 4);
		const int32 AtlasW = GThumbW * GThumbCount;
		const float Aspect = static_cast<float>(GThumbW) / static_cast<float>(GThumbH);

		for (int32 V = 0; V < GThumbCount; ++V)
		{
			const FThumbPalette& P = Pals[V];
			const float Horizon = 0.60f;
			const float WaterLine = 0.735f;
			for (int32 Y = 0; Y < GThumbH; ++Y)
			{
				const float Fy = static_cast<float>(Y) / static_cast<float>(GThumbH - 1);
				for (int32 X = 0; X < GThumbW; ++X)
				{
					const float Fx = static_cast<float>(X) / static_cast<float>(GThumbW - 1);
					const float Px = static_cast<float>(X) + 0.5f;
					const float Py = static_cast<float>(Y) + 0.5f;

					// --- sky + sun
					FLinearColor Col = MixC(P.SkyTop, P.SkyHorizon, FMath::Pow(FMath::Clamp(Fy / Horizon, 0.0f, 1.0f), 1.7f));
					const float Dx = (Fx - P.SunU) * Aspect;
					const float Dy = (Fy - P.SunV);
					const float SunD = FMath::Sqrt(Dx * Dx + Dy * Dy);
					const float Glow = FMath::Exp(-SunD * 7.5f) * 0.50f + FMath::Exp(-SunD * 2.4f) * 0.20f;
					Col = MixC(Col, P.Sun, FMath::Clamp(Glow, 0.0f, 1.0f));
					const float Disc = 1.0f - SmoothStep(0.034f, 0.048f, SunD);
					Col = MixC(Col, MixC(P.Sun, FLinearColor::White, 0.55f), Disc);
					// thin cloud bands
					const float Cloud = SmoothStep(0.55f, 0.95f, FMath::Sin(Fx * 7.0f + P.Phase + Fy * 9.0f) * 0.5f + 0.5f) * FMath::Clamp(1.0f - FMath::Abs(Fy - 0.34f) * 9.0f, 0.0f, 1.0f);
					Col = MixC(Col, MixC(P.SkyHorizon, FLinearColor::White, 0.35f), Cloud * 0.22f);

					// --- far mountains
					const float R1 = FMath::Clamp(Ridge1(Fx, P.Phase), 0.0f, 1.0f);
					const float FarTop = Horizon - 0.04f - 0.23f * R1;
					if (Fy > FarTop)
					{
						const float Depth = FMath::Clamp((Fy - FarTop) / 0.24f, 0.0f, 1.0f);
						FLinearColor Far = MixC(P.FarLight, P.FarDark, FMath::Pow(Depth, 0.7f));
						// snow / lit faces near the peaks
						const float Snow = FMath::Clamp(1.0f - Depth * 3.6f, 0.0f, 1.0f) * FMath::Clamp((R1 - 0.42f) * 2.2f, 0.0f, 1.0f);
						Far = MixC(Far, MixC(P.FarLight, FLinearColor::White, 0.55f), Snow * 0.80f);
						// haze near the base
						Far = MixC(Far, P.SkyHorizon, FMath::Clamp((Depth - 0.55f) * 1.2f, 0.0f, 1.0f) * 0.35f);
						Col = Far;
					}

					// --- near hills (down to the water line)
					const float R2 = FMath::Clamp(Ridge2(Fx, P.Phase), 0.0f, 1.0f);
					const float NearTop = Horizon + 0.015f - 0.12f * R2;
					if (Fy > NearTop && Fy <= WaterLine)
					{
						const float Depth = FMath::Clamp((Fy - NearTop) / 0.14f, 0.0f, 1.0f);
						FLinearColor Near = MixC(MixC(P.Near, P.SkyHorizon, 0.22f), P.Near, FMath::Pow(Depth, 0.6f));
						Near = MixC(Near, P.Near * 0.62f, Depth * 0.5f);
						Col = Near;
					}

					// --- lake
					if (Fy > WaterLine)
					{
						const float Depth = FMath::Clamp((Fy - WaterLine) / (1.0f - WaterLine), 0.0f, 1.0f);
						FLinearColor Water = MixC(MixC(P.Water, P.SkyHorizon, 0.42f), MulA(P.Water, 0.62f), FMath::Pow(Depth, 0.65f));
						// sun reflection column with ripples
						const float Column = FMath::Exp(-FMath::Abs(Fx - P.SunU) * 11.0f);
						const float Ripple = 0.55f + 0.45f * FMath::Sin(Fy * 190.0f + FMath::Sin(Fx * 34.0f) * 2.0f);
						Water = MixC(Water, P.Sun, FMath::Clamp(Column * Ripple * 0.62f, 0.0f, 1.0f));
						// horizontal shimmer
						const float Shimmer = FMath::Sin(Fy * 260.0f + Fx * 9.0f + P.Phase) * 0.5f + 0.5f;
						Water = MixC(Water, MixC(P.Water, FLinearColor::White, 0.5f), Shimmer * 0.06f);
						// shoreline darkening
						Water = MixC(MulA(P.Near, 0.7f), Water, FMath::Clamp(Depth * 14.0f, 0.0f, 1.0f) * 0.6f + 0.4f);
						Col = Water;
					}

					// --- foreground bank
					const float GroundTop = WaterLine + 0.055f + 0.045f * FMath::Sin(Fx * 5.2f + P.Phase) + 0.022f * FMath::Sin(Fx * 13.0f + P.Phase * 2.0f);
					if (Fy > GroundTop)
					{
						const float Depth = FMath::Clamp((Fy - GroundTop) / (1.0f - GroundTop + 0.001f), 0.0f, 1.0f);
						FLinearColor G = MixC(MixC(P.Ground, P.Near, 0.35f), MulA(P.Ground, 0.55f), FMath::Pow(Depth, 0.8f));
						// grass speckle
						const float Speck = FMath::Sin(Fx * 120.0f + P.Phase * 4.0f) * FMath::Sin(Fy * 160.0f + P.Phase * 2.0f);
						G = MixC(G, MixC(P.Ground, P.SkyHorizon, 0.35f), FMath::Clamp(Speck * 0.5f + 0.5f, 0.0f, 1.0f) * 0.10f * (1.0f - Depth));
						Col = G;
					}

					// --- vignette + rounded corners
					const float Vx = (Fx - 0.5f) * 2.0f;
					const float Vy = (Fy - 0.5f) * 2.0f;
					const float Vig = FMath::Clamp(1.0f - 0.28f * (Vx * Vx * 0.5f + Vy * Vy * 0.5f), 0.0f, 1.0f);
					Col = FLinearColor(FMath::Clamp(Col.R * Vig, 0.0f, 1.0f), FMath::Clamp(Col.G * Vig, 0.0f, 1.0f), FMath::Clamp(Col.B * Vig, 0.0f, 1.0f), 1.0f);

					// rounded rect SDF (radius 14) for anti-aliased corners
					const float Hx = static_cast<float>(GThumbW) * 0.5f;
					const float Hy = static_cast<float>(GThumbH) * 0.5f;
					const float Qx = FMath::Abs(Px - Hx) - (Hx - 14.0f);
					const float Qy = FMath::Abs(Py - Hy) - (Hy - 14.0f);
					const float Sd = FMath::Sqrt(FMath::Max(Qx, 0.0f) * FMath::Max(Qx, 0.0f) + FMath::Max(Qy, 0.0f) * FMath::Max(Qy, 0.0f)) + FMath::Min(FMath::Max(Qx, Qy), 0.0f) - 14.0f;
					const float Alpha = FMath::Clamp(0.5f - Sd, 0.0f, 1.0f);
					if (Alpha <= 0.001f)
					{
						continue;
					}

					const int32 Ax = V * GThumbW + X;
					uint8* Dst = &Pixels[(Y * AtlasW + Ax) * 4];
					Dst[0] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Col.B * 255.0f), 0, 255));
					Dst[1] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Col.G * 255.0f), 0, 255));
					Dst[2] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Col.R * 255.0f), 0, 255));
					Dst[3] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Alpha * 255.0f), 0, 255));
				}
			}
		}

		UTexture2D* Tex = UTexture2D::CreateTransient(AtlasW, GThumbH, PF_B8G8R8A8, NAME_None, MakeArrayView(Pixels.GetData(), Pixels.Num()));
		if (!Tex)
		{
			return;
		}
		Tex->SRGB = true;
		Tex->Filter = TextureFilter::TF_Bilinear;
		Tex->AddressX = TextureAddress::TA_Clamp;
		Tex->AddressY = TextureAddress::TA_Clamp;
		Tex->UpdateResource();
		S.Texture.Reset(Tex);

		S.Brush = FSlateBrush();
		S.Brush.DrawAs = ESlateBrushDrawType::Image;
		S.Brush.Tiling = ESlateBrushTileType::NoTile;
		S.Brush.ImageType = ESlateBrushImageType::FullColor;
		S.Brush.ImageSize = FVector2D(AtlasW, GThumbH);
		S.Brush.TintColor = FLinearColor::White;
		S.Brush.SetResourceObject(Tex);
	}

	/** Draws a rounded landscape thumbnail (variant 0..3) stretched into the rect. */
	void DrawThumb(const FCtx& C, float X, float Y, float Wd, float Ht, int32 Variant)
	{
		FThumbState& S = GetThumbState();
		if (!S.bBuilt)
		{
			BuildThumbs(S);
		}
		if (!S.Texture.IsValid())
		{
			DlgRound(C, X, Y, Wd, Ht, 10.0f * C.S, FLinearColor(0.10f, 0.12f, 0.16f, 1.0f), ExoUI::ColBorder, 1.0f);
			return;
		}
		const int32 V = ((Variant % GThumbCount) + GThumbCount) % GThumbCount;
		const float AtlasW = static_cast<float>(GThumbW * GThumbCount);
		const float Inset = 0.5f / AtlasW;
		const float U0 = (static_cast<float>(V * GThumbW) / AtlasW) + Inset * 0.25f;
		const float U1 = (static_cast<float>((V + 1) * GThumbW) / AtlasW) - Inset * 0.25f;
		S.Brush.SetUVRegion(FBox2f(FVector2f(U0, 0.0f), FVector2f(U1, 1.0f)));
		FSlateDrawElement::MakeBox(C.Out, C.Layer, C.Geo.ToPaintGeometry(FVector2f(Wd, Ht), FSlateLayoutTransform(FVector2f(X, Y))), &S.Brush, ESlateDrawEffect::None, FLinearColor::White);
	}

	int32 VariantForSlot(const FString& Slot)
	{
		uint32 Hash = 2166136261u;
		for (int32 i = 0; i < Slot.Len(); ++i)
		{
			Hash ^= static_cast<uint32>(Slot[i]);
			Hash *= 16777619u;
		}
		return static_cast<int32>(Hash % GThumbCount);
	}

	FString LocalizedKey(const TCHAR* Ru, const TCHAR* En)
	{
		return ExoLoc::Tr(Ru, En);
	}

	/** Localized format helpers (FString::Printf requires compile-time literal format strings). */
	FString LocInt(const TCHAR* Ru, const TCHAR* En, int32 Value)
	{
		return ExoLoc::Tr(Ru, En).Replace(TEXT("%d"), *FString::FromInt(Value));
	}

	FString LocUInt(const TCHAR* Ru, const TCHAR* En, uint32 Value)
	{
		return ExoLoc::Tr(Ru, En).Replace(TEXT("%u"), *FString::Printf(TEXT("%u"), Value));
	}

	FString LocStr(const TCHAR* Ru, const TCHAR* En, const FString& Value)
	{
		return ExoLoc::Tr(Ru, En).Replace(TEXT("%s"), *Value);
	}
}

using namespace ExoMainMenuPrivate;

// ============================================================================ widget
class SExoMainMenu : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SExoMainMenu) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, UExoUISubsystem* InUI);

	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(1920.0f, 1080.0f); }
	virtual bool SupportsKeyboardFocus() const override { return true; }
	virtual bool ComputeVolatility() const override { return true; }
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override;
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	virtual FReply OnKeyChar(const FGeometry& MyGeometry, const FCharacterEvent& InCharacterEvent) override;

private:
	enum class EHit : uint8
	{
		None, RootBtn, CloseBtn, BackBtn, SaveEntry, SaveDelete, SavePrimary, SettingsCat, QualityChip,
		PresetMin, // Stage 5.6: one-click «Минимум (слабый ПК)» graphics preset chip
		CyclerPrev, CyclerNext, Slider, Toggle, LangChip, SettingsReset, SettingsApply, TextField,
		HostBtn, JoinBtn, AccentSwatch, CharSave, PauseBtn,
		SeedRandom, // Stage 5.3: Saves page «Случайный» / "Random" seed button
		NetSaveEntry, NetHostSavedBtn // Stage 5.6: Multiplayer page saved-world list row + «Открыть для сети» button
	};

	enum class EField : uint8 { None = 0, Seed = 1, Slot = 2, IP = 3, Name = 4 };
	enum class ESlider : int32 { None = -1, ViewDistance = 0, FOV = 1, Volume = 2, MouseSensitivity = 3, ScreenPercentage = 4, FarTerrainDistance = 5, GrassDensity = 6 };
	// Stage 5.6: Graphics page toggle ids (EHit::Toggle Param).
	enum EToggle : int32
	{
		TgVSync = 0, TgLumenGI = 1, TgReflections = 2, TgBloom = 3, TgMotionBlur = 4, TgLensFlare = 5,
		TgMountainFog = 6, TgSkyBodies = 7, TgWaterMist = 8, TgFarTerrain = 9, TgAnimations = 10
	};

	struct FHit
	{
		FSlateRect Rect;
		EHit Type = EHit::None;
		int32 Param = 0;
	};

	// ---- hit-testing helpers
	void AddHit(float X, float Y, float Wd, float Ht, EHit Type, int32 Param);
	bool IsHover(float X, float Y, float Wd, float Ht) const;
	const FHit* FindHit(const FVector2D& P) const;
	void ClearPressed() { PressedType = EHit::None; PressedParam = -1; PressedTime = 0.0; }

	// ---- page entry / actions
	void SyncPageState();
	void OnPageEntered(EExoUIState NewState, EExoMainMenuPage NewPage);
	void HandleClick(const FHit& Hit);
	void CycleControl(int32 ControlId, int32 Dir);
	void ApplySliderFromMouse(const FHit& Hit, float LocalX);
	/** Maps a 0..1 track position to the draft value (shared by real mouse drags and the Exo.UI.QASliderDrag QA hook). */
	void ApplySliderValue(int32 SliderId, float T);
	void ResetDraft();
	void ApplyDraft();
	void SyncDraftFromUI();
	void BuildResList(int32 CurX, int32 CurY);
	/** Stage 5.6: fills every graphics draft value from the preset defaults (bMinimum = one-click weak-PC preset, Quality = Low). */
	void ApplyPresetToDraft(int32 PresetIndex, bool bMinimum);
	void SetNotice(const FString& Text, bool bError, double Seconds = 3.2);
	void SubmitActiveField();
	// Stage 5.3: Saves-page world seed (shared SeedText with the Network page).
	uint32 GetSeedFromText() const;
	void StartNewWorldFromSeed();
	void ApplyRandomSeed();
	int32 ResCount() const { return ResList.Num(); }

	// ---- painting
	void Paint(const FGeometry& Geo, FSlateWindowElementList& Out, int32 LayerId);
	void PaintRoot(const FCtx& C);
	void PaintSaves(const FCtx& C, float PX, float PY, float PW, float PH, float FY);
	void PaintSettings(const FCtx& C, float PX, float PY, float PW, float PH, float FY);
	void PaintNetwork(const FCtx& C, float PX, float PY, float PW, float PH, float FY);
	void PaintCharacter(const FCtx& C, float PX, float PY, float PW, float PH, float FY);
	void PaintPause(const FCtx& C);

	// ---- shared widgets
	void DrawLogo(const FCtx& C, float X, float Y, float Em, bool bArc) const;
	void DrawPanelChrome(const FCtx& C, float PX, float PY, float PW, float PH, const TCHAR* IconId, const FString& Title);
	void DrawMenuButton(const FCtx& C, float X, float Y, float Wd, float Ht, const TCHAR* IconId, const FString& Label,
		bool bPrimary, bool bEnabled, bool bHover, float FontPx);
	void DrawFooterButton(const FCtx& C, float X, float Y, float Wd, float Ht, const TCHAR* IconId, const FString& Label,
		bool bPrimary, bool bEnabled, bool bHover, float FontPx = 18.0f);
	void DrawSubpageBackdrop(const FCtx& C);
	void DrawNotice(const FCtx& C, float CenterX, float CenterY);
	void DrawField(const FCtx& C, float X, float Y, float Wd, float Ht, EField Field, const FString& Value, const FString& Placeholder, float FontPx);
	void DrawCycler(const FCtx& C, float X, float Y, float Wd, float Ht, int32 ControlId, const FString& Value, float FontPx);
	void DrawSliderRow(const FCtx& C, float LabelX, float TrackX, float TrackW, float ValueRightX, float CenterY, ESlider SliderId, const FString& Label, float Value01, const FString& ValueText);
	void DrawToggle(const FCtx& C, float RightX, float CenterY, bool bOn, const FString& ValueText, int32 ToggleId);
	void DrawChipButton(const FCtx& C, float X, float Y, float Wd, float Ht, const FString& Label, bool bActive, bool bHover, float FontPx);
	FString GetNetStatus(FLinearColor& OutDot) const;
	FString GetProfileName() const;

	// ---- data
	TWeakObjectPtr<UExoUISubsystem> UI;
	TArray<FHit> Hits;
	FVector2D MousePos = FVector2D(-10000.0, -10000.0);
	EHit PressedType = EHit::None;
	int32 PressedParam = -1;
	double PressedTime = 0.0;
	double LastClickTime = 0.0;
	EHit LastClickType = EHit::None;
	int32 LastClickParam = -1;
	ESlider ActiveSlider = ESlider::None;
	EField ActiveField = EField::None;
	double CaretPhaseStart = 0.0;
	float LastScale = 1.0f;

	// page transition tracking
	EExoUIState LastState = EExoUIState::Boot;
	EExoMainMenuPage LastPage = EExoMainMenuPage::Root;
	bool bLastPauseSearch = false;

	// saves page
	int32 SelectedSave = 0;
	float SaveScroll = 0.f; // pixel scroll offset of the entry list (the first row is taller: it embeds the seed editor)
	bool bSeedInit = false; // SeedText initialised from UExoWorldSettings::WorldSeed on first use

	// Stage 5.6: Multiplayer page «Создать сервер из сохранённого мира» (index into U->GetSaves(), -1 = none selected)
	int32 SelectedNetSave = -1;
	float NetSaveScroll = 0.f; // pixel scroll offset of the compact saved-world list

	// Stage 5.6: Settings → Graphics content scroll (pixel offset; only the Graphics page overflows the dialog).
	mutable float SettingsScroll = 0.f;
	mutable float SettingsScrollMax = 0.f;

	// settings draft (defaults = Medium preset + borderless fullscreen at the desktop resolution)
	struct FSettingsDraft
	{
		int32 Category = 0;
		int32 Quality = 1;
		bool bMinimumPreset = false; // Stage 5.6: «Минимум (слабый ПК)» chip active (Quality stays Low)
		int32 ResIdx = 0;
		int32 WindowMode = 1;        // 0 windowed, 1 borderless fullscreen (default), 2 exclusive fullscreen
		float ViewDistance = 0.6f;   // Stage 5.6: r.ViewDistanceScale 0.20..1.50
		int32 Shadow = 2;            // Stage 5.6: 0 off, 1 low, 2 medium, 3 high
		int32 AA = 2;                // Stage 5.6: 0 off, 1 FXAA, 2 TAA, 3 TSR
		int32 VSync = 0;
		int32 MaxFPS = 0;            // 0 = unlimited, or 30/60/75/90/120/144/165/240
		int32 ScreenPercentage = 100;
		int32 LumenGI = 1;
		int32 Reflections = 0;
		int32 Bloom = 1;
		int32 MotionBlur = 0;
		int32 LensFlare = 0;
		int32 Clouds = 2;            // 0 off, 1 lite, 2 full
		int32 MountainFog = 1;
		int32 SkyBodies = 1;         // stars + moon
		int32 WaterQuality = 1;      // 0..3
		int32 WaterMist = 1;
		int32 FarTerrain = 1;
		float FarTerrainDistance = 2800.0f; // meters 400..4000
		float GrassDensity = 1.0f;   // grass + shrubs 0..1
		int32 Animations = 1;        // spawn-in growth animations + wind
		float FOV = 92.0f;
		float Volume = 80.0f;
		float MouseSensitivity = 1.0f; // Stage 5.1: Controls slider, 0.2..3.0 (default 1.0)
	};
	FSettingsDraft Draft;
	TArray<FIntPoint> ResList;

	// text fields (SeedText is shared by the Network hosting page and the Saves page "New world" row)
	FString SeedText = TEXT("12346");
	FString SlotText = TEXT("MP_Server");
	FString IpText;
	FString NameText;

	// character page
	uint8 AccentIndex = 0;

	// notice toast
	FString NoticeText;
	double NoticeUntil = 0.0;
	bool bNoticeError = false;
};

// ============================================================================ construction

void SExoMainMenu::Construct(const FArguments& InArgs, UExoUISubsystem* InUI)
{
	UI = InUI;
	ResList = { FIntPoint(1280, 720), FIntPoint(1366, 768), FIntPoint(1600, 900), FIntPoint(1920, 1080), FIntPoint(2560, 1080), FIntPoint(2560, 1440), FIntPoint(3440, 1440), FIntPoint(3840, 2160) };
}

void SExoMainMenu::AddHit(float X, float Y, float Wd, float Ht, EHit Type, int32 Param)
{
	FHit H;
	H.Rect = FSlateRect(X, Y, X + Wd, Y + Ht);
	H.Type = Type;
	H.Param = Param;
	Hits.Add(H);
}

bool SExoMainMenu::IsHover(float X, float Y, float Wd, float Ht) const
{
	return MousePos.X >= X && MousePos.X <= X + Wd && MousePos.Y >= Y && MousePos.Y <= Y + Ht;
}

const SExoMainMenu::FHit* SExoMainMenu::FindHit(const FVector2D& P) const
{
	const float X = static_cast<float>(P.X);
	const float Y = static_cast<float>(P.Y);
	for (int32 i = Hits.Num() - 1; i >= 0; --i)
	{
		const FHit& H = Hits[i];
		if (X >= H.Rect.Left && X <= H.Rect.Right && Y >= H.Rect.Top && Y <= H.Rect.Bottom)
		{
			return &H;
		}
	}
	return nullptr;
}

// ============================================================================ mouse / keyboard

FReply SExoMainMenu::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	MousePos = Local;
	if (ActiveSlider != ESlider::None && MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton))
	{
		for (const FHit& H : Hits)
		{
			if (H.Type == EHit::Slider && H.Param == static_cast<int32>(ActiveSlider))
			{
				ApplySliderFromMouse(H, static_cast<float>(Local.X));
				break;
			}
		}
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

FReply SExoMainMenu::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return FReply::Unhandled();
	}
	const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	MousePos = Local;
	const FKey Button = MouseEvent.GetEffectingButton();
	const FHit* Hit = FindHit(Local);

	if (Button == EKeys::RightMouseButton)
	{
		if (Hit && (Hit->Type == EHit::CyclerNext || Hit->Type == EHit::CyclerPrev))
		{
			CycleControl(Hit->Param, Hit->Type == EHit::CyclerNext ? -1 : 1);
			return FReply::Handled();
		}
		return FReply::Handled();
	}
	if (Button != EKeys::LeftMouseButton)
	{
		return FReply::Unhandled();
	}

	const double Now = FPlatformTime::Seconds();
	if (Hit)
	{
		if (Hit->Type == EHit::Slider)
		{
			ActiveSlider = static_cast<ESlider>(Hit->Param);
			ApplySliderFromMouse(*Hit, static_cast<float>(Local.X));
			ClearPressed();
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
		}
		// Double click on a save entry loads it right away.
		if (Hit->Type == EHit::SaveEntry)
		{
			if (LastClickType == EHit::SaveEntry && LastClickParam == Hit->Param && (Now - LastClickTime) < 0.40)
			{
				SelectedSave = Hit->Param;
				LastClickTime = 0.0;
				LastClickType = EHit::None;
				HandleClick(*Hit);
				ClearPressed();
				return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
			}
			LastClickTime = Now;
			LastClickType = EHit::SaveEntry;
			LastClickParam = Hit->Param;
		}
		else
		{
			LastClickType = EHit::None;
		}
		if (Hit->Type == EHit::TextField)
		{
			ActiveField = static_cast<EField>(Hit->Param);
			CaretPhaseStart = Now;
		}
		PressedType = Hit->Type;
		PressedParam = Hit->Param;
		PressedTime = Now;
	}
	else
	{
		PressedType = EHit::None;
		PressedParam = -1;
	}
	return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
}

FReply SExoMainMenu::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
	{
		return FReply::Handled();
	}
	const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	MousePos = Local;

	if (ActiveSlider != ESlider::None)
	{
		ActiveSlider = ESlider::None;
		return FReply::Handled();
	}

	if (PressedType != EHit::None)
	{
		const FHit* Hit = FindHit(Local);
		const bool bSame = Hit && Hit->Type == PressedType && Hit->Param == PressedParam;
		const bool bQuick = (FPlatformTime::Seconds() - PressedTime) < 1.5;
		ClearPressed();
		if (bSame && bQuick)
		{
			HandleClick(*Hit);
		}
	}
	return FReply::Handled();
}

FReply SExoMainMenu::OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return FReply::Unhandled();
	}
	if (U->GetMenuPage() == EExoMainMenuPage::Saves && U->GetState() != EExoUIState::Paused)
	{
		// Pixel scroll: the first row («Новый мир» + seed editor) is taller than the save rows.
		const float S = FMath::Max(0.5f, LastScale);
		const float RowH = 88.0f * S;
		const float RowGap = 10.0f * S;
		const float RowH0 = 142.0f * S;
		const float ViewH = 6.0f * RowH + 5.0f * RowGap;
		const float TotalH = RowH0 + static_cast<float>(U->GetSaves().Num()) * (RowH + RowGap);
		const float MaxScroll = FMath::Max(0.0f, TotalH - ViewH);
		const float Step = RowH + RowGap;
		SaveScroll = FMath::Clamp(SaveScroll + (MouseEvent.GetWheelDelta() > 0.0f ? -Step : Step), 0.0f, MaxScroll);
		return FReply::Handled();
	}
	if (U->GetMenuPage() == EExoMainMenuPage::Network && U->GetState() != EExoUIState::Paused)
	{
		// Stage 5.6: compact saved-world list of the Multiplayer page (5 visible rows, 30 high, 4 gap).
		const float S = FMath::Max(0.5f, LastScale);
		const float Step = 34.0f * S;
		const float ViewH = 5.0f * Step - 4.0f * S;
		const float TotalH = U->GetSaves().Num() > 0 ? U->GetSaves().Num() * Step - 4.0f * S : 0.0f;
		const float MaxScroll = FMath::Max(0.0f, TotalH - ViewH);
		NetSaveScroll = FMath::Clamp(NetSaveScroll + (MouseEvent.GetWheelDelta() > 0.0f ? -Step : Step), 0.0f, MaxScroll);
		return FReply::Handled();
	}
	if (U->GetMenuPage() == EExoMainMenuPage::Settings)
	{
		// Stage 5.6: the Graphics settings page is longer than the dialog; the wheel scrolls its content (other
		// categories never overflow, so their SettingsScrollMax is 0 and the wheel is a no-op there).
		const float S = FMath::Max(0.5f, LastScale);
		const float Step = 72.0f * S;
		SettingsScroll = FMath::Clamp(SettingsScroll + (MouseEvent.GetWheelDelta() > 0.0f ? -Step : Step), 0.0f, FMath::Max(0.0f, SettingsScrollMax));
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

void SExoMainMenu::OnMouseLeave(const FPointerEvent& MouseEvent)
{
	MousePos = FVector2D(-10000.0, -10000.0);
}

FReply SExoMainMenu::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return FReply::Unhandled();
	}
	const FKey Key = InKeyEvent.GetKey();
	if (Key == EKeys::Escape)
	{
		ActiveSlider = ESlider::None;
		if (ActiveField != EField::None)
		{
			// Esc while a text field is being edited only drops the focus (a second Esc leaves the page).
			ActiveField = EField::None;
			return FReply::Handled();
		}
		U->OnEscape();
		return FReply::Handled();
	}
	// Stage 5.3: Enter on the Saves page with «Новый мир» selected starts a new world with the seed from the field.
	if (Key == EKeys::Enter && ActiveField == EField::None)
	{
		if (U->GetMenuPage() == EExoMainMenuPage::Saves && U->GetState() != EExoUIState::Paused && SelectedSave == 0)
		{
			StartNewWorldFromSeed();
			return FReply::Handled();
		}
	}
	if (ActiveField != EField::None)
	{
		if (Key == EKeys::BackSpace)
		{
			FString* Buf = nullptr;
			switch (ActiveField)
			{
			case EField::Seed: Buf = &SeedText; break;
			case EField::Slot: Buf = &SlotText; break;
			case EField::IP: Buf = &IpText; break;
			case EField::Name: Buf = &NameText; break;
			default: break;
			}
			if (Buf && Buf->Len() > 0)
			{
				Buf->LeftChopInline(1);
			}
			CaretPhaseStart = FPlatformTime::Seconds();
			return FReply::Handled();
		}
		if (Key == EKeys::Enter)
		{
			SubmitActiveField();
			return FReply::Handled();
		}
		if (Key == EKeys::Tab)
		{
			// Cycle through the editable fields of the current page.
			const EExoMainMenuPage Page = U->GetMenuPage();
			if (Page == EExoMainMenuPage::Network)
			{
				ActiveField = ActiveField == EField::Seed ? EField::Slot : (ActiveField == EField::Slot ? EField::IP : EField::Seed);
			}
			CaretPhaseStart = FPlatformTime::Seconds();
			return FReply::Handled();
		}
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

FReply SExoMainMenu::OnKeyChar(const FGeometry& MyGeometry, const FCharacterEvent& InCharacterEvent)
{
	if (ActiveField == EField::None)
	{
		return FReply::Unhandled();
	}
	const TCHAR Ch = InCharacterEvent.GetCharacter();
	if (Ch < 32 || Ch == 127)
	{
		return FReply::Handled();
	}
	switch (ActiveField)
	{
	case EField::Seed:
		if (Ch >= TEXT('0') && Ch <= TEXT('9') && SeedText.Len() < 10)
		{
			SeedText.AppendChar(Ch);
		}
		break;
	case EField::Slot:
		if (((Ch >= TEXT('0') && Ch <= TEXT('9')) || (Ch >= TEXT('A') && Ch <= TEXT('Z')) || (Ch >= TEXT('a') && Ch <= TEXT('z')) || Ch == TEXT('_') || Ch == TEXT('-')) && SlotText.Len() < 24)
		{
			SlotText.AppendChar(Ch);
		}
		break;
	case EField::IP:
		if (((Ch >= TEXT('0') && Ch <= TEXT('9')) || (Ch >= TEXT('A') && Ch <= TEXT('Z')) || (Ch >= TEXT('a') && Ch <= TEXT('z')) || Ch == TEXT('.') || Ch == TEXT(':') || Ch == TEXT('-')) && IpText.Len() < 48)
		{
			IpText.AppendChar(Ch);
		}
		break;
	case EField::Name:
		if (NameText.Len() < 20)
		{
			NameText.AppendChar(Ch);
		}
		break;
	default:
		break;
	}
	CaretPhaseStart = FPlatformTime::Seconds();
	return FReply::Handled();
}

void SExoMainMenu::SubmitActiveField()
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const EField Field = ActiveField;
	ActiveField = EField::None;
	if (Field == EField::IP)
	{
		const FString Addr = IpText.TrimStartAndEnd();
		if (Addr.IsEmpty())
		{
			SetNotice(LocalizedKey(TEXT("Введите адрес сервера"), TEXT("Enter a server address")), true);
		}
		else
		{
			U->JoinGame(Addr);
		}
	}
	else if (Field == EField::Name)
	{
		U->ApplyCharacterProfile(NameText, AccentIndex);
		SetNotice(LocalizedKey(TEXT("Профиль сохранён"), TEXT("Profile saved")), false);
	}
}

// ============================================================================ Saves page world seed (Stage 5.3)

uint32 SExoMainMenu::GetSeedFromText() const
{
	// OnKeyChar enforces digits only (max 10 characters). An empty or all-zero value falls back to the seed configured
	// in UExoWorldSettings; anything above uint32 is clamped to 4294967295.
	const FString Trimmed = SeedText.TrimStartAndEnd();
	const int64 Parsed = Trimmed.IsEmpty() ? 0 : FCString::Atoi64(*Trimmed);
	if (Parsed <= 0)
	{
		return UExoWorldSettings::Get()->WorldSeed;
	}
	return static_cast<uint32>(FMath::Min<int64>(Parsed, static_cast<int64>(MAX_uint32)));
}

void SExoMainMenu::ApplyRandomSeed()
{
	// Readable random seed in [1 .. 999 999 999] (always fits uint32 and 10 digits).
	const int32 R = FMath::RandRange(1, 999999999);
	SeedText = FString::FromInt(R);
	CaretPhaseStart = FPlatformTime::Seconds();
	if (UExoUISubsystem* U = UI.Get())
	{
		if (U->GetMenuPage() == EExoMainMenuPage::Saves && U->GetState() != EExoUIState::Paused)
		{
			SelectedSave = 0;
		}
	}
}

void SExoMainMenu::StartNewWorldFromSeed()
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	ActiveField = EField::None;
	const uint32 Seed = GetSeedFromText();
	// Show the effective (clamped) seed in the field, then launch the new single-player world with Seed= in the options.
	SeedText = FString::Printf(TEXT("%u"), Seed);
	SetNotice(LocUInt(TEXT("Создание мира с сидом %u…"), TEXT("Creating world with seed %u…"), Seed), false);
	U->StartNewWorld(Seed);
}

// ============================================================================ page helpers

void SExoMainMenu::SetNotice(const FString& Text, bool bError, double Seconds)
{
	NoticeText = Text;
	bNoticeError = bError;
	NoticeUntil = FPlatformTime::Seconds() + Seconds;
}

FString SExoMainMenu::GetProfileName() const
{
	if (UExoUISubsystem* U = UI.Get())
	{
		if (AExoPlayerController* PC = U->GetExoPC())
		{
			if (const UExoProfileComponent* Profile = PC->GetProfile())
			{
				const FString Name = Profile->GetEffectiveName();
				if (!Name.IsEmpty())
				{
					return Name;
				}
			}
		}
	}
	return LocalizedKey(TEXT("Выживший"), TEXT("Survivor"));
}

FString SExoMainMenu::GetNetStatus(FLinearColor& OutDot) const
{
	OutDot = ExoUI::ColGreen;
	UExoUISubsystem* U = UI.Get();
	UWorld* World = U ? U->GetWorld() : nullptr;
	if (!World)
	{
		OutDot = ExoUI::ColTextFaint;
		return LocalizedKey(TEXT("Неизвестно"), TEXT("Unknown"));
	}
	const ENetMode Mode = World->GetNetMode();
	const int32 Players = World->GetGameState() ? World->GetGameState()->PlayerArray.Num() : 1;
	if (Mode == NM_Standalone)
	{
		return LocalizedKey(TEXT("Локально"), TEXT("Local"));
	}
	if (Mode == NM_ListenServer)
	{
		return LocInt(TEXT("Хост · %d игроков"), TEXT("Host · %d players"), FMath::Max(1, Players));
	}
	if (Mode == NM_DedicatedServer)
	{
		return LocInt(TEXT("Сервер · %d игроков"), TEXT("Server · %d players"), Players);
	}
	if (Mode == NM_Client)
	{
		AExoPlayerController* PC = U->GetExoPC();
		if (!PC || PC->GetNetConnection() == nullptr)
		{
			OutDot = ExoUI::ColRed;
			return LocalizedKey(TEXT("Нет соединения"), TEXT("No connection"));
		}
		if (PC->PlayerState == nullptr)
		{
			OutDot = ExoUI::ColStatOrange;
			return LocalizedKey(TEXT("Подключение…"), TEXT("Connecting…"));
		}
		OutDot = ExoUI::ColCyan;
		return LocInt(TEXT("В сети · %d игроков"), TEXT("Online · %d players"), FMath::Max(1, Players));
	}
	OutDot = ExoUI::ColTextFaint;
	return LocalizedKey(TEXT("Нет соединения"), TEXT("No connection"));
}

void SExoMainMenu::SyncDraftFromUI()
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const int32 CurX = U->GetSettingInt(TEXT("ResX"), 1920);
	const int32 CurY = U->GetSettingInt(TEXT("ResY"), 1080);
	BuildResList(CurX, CurY);
	int32 ResIdx = 0;
	for (int32 i = 0; i < ResList.Num(); ++i)
	{
		if (ResList[i].X == CurX && ResList[i].Y == CurY)
		{
			ResIdx = i;
			break;
		}
	}
	Draft.ResIdx = ResIdx;
	Draft.Quality = FMath::Clamp(static_cast<int32>(U->GetQualityPreset()), 0, 3);
	Draft.bMinimumPreset = U->GetSettingInt(TEXT("MinPreset"), 0) != 0 && Draft.Quality == 0;
	// Stage 5.6: every expanded graphics value comes from [ExoWorld.Settings] (defaults follow the active preset).
	const ExoGraphics::FValues V = U->GetStoredGraphicsValues();
	Draft.WindowMode = FMath::Clamp(U->GetSettingInt(TEXT("WindowMode"), 1), 0, 2);
	Draft.Shadow = V.ShadowLevel;
	Draft.AA = V.AntiAliasing;
	Draft.ViewDistance = FMath::Clamp(V.ViewDistance, 0.2f, 1.5f);
	Draft.VSync = V.VSync;
	Draft.MaxFPS = V.MaxFPS;
	Draft.ScreenPercentage = V.ScreenPercentage;
	Draft.LumenGI = V.LumenGI;
	Draft.Reflections = V.Reflections;
	Draft.Bloom = V.Bloom;
	Draft.MotionBlur = V.MotionBlur;
	Draft.LensFlare = V.LensFlare;
	Draft.Clouds = V.Clouds;
	Draft.MountainFog = V.MountainFog;
	Draft.SkyBodies = V.SkyBodies;
	Draft.WaterQuality = V.WaterQuality;
	Draft.WaterMist = V.WaterMist;
	Draft.FarTerrain = V.FarTerrain;
	Draft.FarTerrainDistance = FMath::Clamp(V.FarTerrainDistance, 400.0f, 4000.0f);
	Draft.GrassDensity = FMath::Clamp(V.GrassDensity, 0.0f, 1.0f);
	Draft.Animations = V.Animations;
	Draft.FOV = FMath::Clamp(U->GetSettingFloat(TEXT("FOV"), 92.0f), 80.0f, 110.0f);
	Draft.Volume = FMath::Clamp(U->GetSettingFloat(TEXT("Volume"), 80.0f), 0.0f, 100.0f);
	Draft.MouseSensitivity = FMath::Clamp(U->GetSettingFloat(TEXT("MouseSensitivity"), 1.0f), 0.2f, 3.0f);
}

void SExoMainMenu::ApplyPresetToDraft(int32 PresetIndex, bool bMinimum)
{
	const ExoGraphics::FValues V = ExoGraphics::DefaultsForPreset(PresetIndex, bMinimum);
	Draft.Quality = FMath::Clamp(PresetIndex, 0, 3);
	Draft.bMinimumPreset = bMinimum;
	Draft.ViewDistance = V.ViewDistance;
	Draft.Shadow = V.ShadowLevel;
	Draft.AA = V.AntiAliasing;
	Draft.VSync = V.VSync;
	Draft.MaxFPS = V.MaxFPS;
	Draft.ScreenPercentage = V.ScreenPercentage;
	Draft.LumenGI = V.LumenGI;
	Draft.Reflections = V.Reflections;
	Draft.Bloom = V.Bloom;
	Draft.MotionBlur = V.MotionBlur;
	Draft.LensFlare = V.LensFlare;
	Draft.Clouds = V.Clouds;
	Draft.MountainFog = V.MountainFog;
	Draft.SkyBodies = V.SkyBodies;
	Draft.WaterQuality = V.WaterQuality;
	Draft.WaterMist = V.WaterMist;
	Draft.FarTerrain = V.FarTerrain;
	Draft.FarTerrainDistance = V.FarTerrainDistance;
	Draft.GrassDensity = V.GrassDensity;
	Draft.Animations = V.Animations;
}

void SExoMainMenu::BuildResList(int32 CurX, int32 CurY)
{
	const FIntPoint Cur(CurX, CurY);
	if (!ResList.Contains(Cur))
	{
		ResList.Add(Cur);
		ResList.Sort([](const FIntPoint& A, const FIntPoint& B)
		{
			return A.X != B.X ? A.X < B.X : A.Y < B.Y;
		});
	}
}

void SExoMainMenu::ResetDraft()
{
	const int32 KeepCategory = Draft.Category;
	UExoUISubsystem* U = UI.Get();
	// Resets every draft value to its default (incl. Stage 5.1 MouseSensitivity = 1.0f, FOV, Volume, ...). Like FOV and
	// Volume, the reset only takes effect in the config when the user presses Apply (ApplyDraft → SaveUserSettings).
	// Stage 5.6 defaults: Medium preset values + display = borderless fullscreen at the desktop resolution.
	Draft = FSettingsDraft();
	Draft.Category = KeepCategory;
	const FIntPoint Desk = U ? U->GetDesktopResolution() : FIntPoint(1920, 1080);
	BuildResList(Desk.X, Desk.Y);
	for (int32 i = 0; i < ResList.Num(); ++i)
	{
		if (ResList[i].X == Desk.X && ResList[i].Y == Desk.Y)
		{
			Draft.ResIdx = i;
			break;
		}
	}
	ApplyPresetToDraft(1, false); // Medium
	ExoLoc::SetLanguage(EExoLanguage::Russian);
	SetNotice(LocalizedKey(TEXT("Сброшено. Нажмите «Применить», чтобы сохранить."), TEXT("Reset. Press Apply to save.")), false);
}

void SExoMainMenu::ApplyDraft()
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const FIntPoint Res = ResList.IsValidIndex(Draft.ResIdx) ? ResList[Draft.ResIdx] : FIntPoint(1920, 1080);
	U->ApplyQualityPreset(static_cast<EExoQualityPreset>(FMath::Clamp(Draft.Quality, 0, 3)));
	// Stage 5.6: persist every expanded graphics key first; ApplyDisplaySettings (resolution, window mode, VSync,
	// view distance, shadow level, FOV) then calls ApplyGraphicsSettings which applies all renderer cvars.
	U->SetSettingInt(TEXT("MinPreset"), Draft.bMinimumPreset ? 1 : 0);
	U->SetSettingInt(TEXT("ShadowQuality"), ExoGraphics::ClampShadowLevel(Draft.Shadow));
	U->SetSettingInt(TEXT("AntiAliasing"), ExoGraphics::ClampAntiAliasing(Draft.AA));
	U->SetSettingInt(TEXT("VSync"), Draft.VSync ? 1 : 0);
	U->SetSettingInt(TEXT("MaxFPS"), ExoGraphics::ClampMaxFPS(Draft.MaxFPS));
	U->SetSettingInt(TEXT("ScreenPercentage"), FMath::RoundToInt(ExoGraphics::ClampScreenPercentage(static_cast<float>(Draft.ScreenPercentage))));
	U->SetSettingInt(TEXT("LumenGI"), Draft.LumenGI ? 1 : 0);
	U->SetSettingInt(TEXT("Reflections"), Draft.Reflections ? 1 : 0);
	U->SetSettingInt(TEXT("Bloom"), Draft.Bloom ? 1 : 0);
	U->SetSettingInt(TEXT("MotionBlur"), Draft.MotionBlur ? 1 : 0);
	U->SetSettingInt(TEXT("LensFlare"), Draft.LensFlare ? 1 : 0);
	U->SetSettingInt(TEXT("Clouds"), ExoGraphics::ClampClouds(Draft.Clouds));
	U->SetSettingInt(TEXT("MountainFog"), Draft.MountainFog ? 1 : 0);
	U->SetSettingInt(TEXT("SkyBodies"), Draft.SkyBodies ? 1 : 0);
	U->SetSettingInt(TEXT("WaterQuality"), ExoGraphics::ClampWaterQuality(Draft.WaterQuality));
	U->SetSettingInt(TEXT("WaterMist"), Draft.WaterMist ? 1 : 0);
	U->SetSettingInt(TEXT("FarTerrain"), Draft.FarTerrain ? 1 : 0);
	U->SetSettingFloat(TEXT("FarTerrainDistance"), ExoGraphics::ClampFarTerrainMeters(Draft.FarTerrainDistance));
	U->SetSettingFloat(TEXT("GrassDensity"), ExoGraphics::ClampGrassDensity(Draft.GrassDensity));
	U->SetSettingInt(TEXT("Animations"), Draft.Animations ? 1 : 0);
	U->ApplyDisplaySettings(Res.X, Res.Y, Draft.WindowMode, Draft.ViewDistance, Draft.Shadow, Draft.FOV);
	U->SetSettingFloat(TEXT("Volume"), Draft.Volume);
	// Stage 5.1: Controls → mouse sensitivity (persisted to [ExoWorld.Settings] MouseSensitivity by SaveUserSettings).
	U->SetSettingFloat(TEXT("MouseSensitivity"), FMath::Clamp(Draft.MouseSensitivity, 0.2f, 3.0f));
	U->SaveUserSettings();
	SetNotice(LocalizedKey(TEXT("Настройки применены"), TEXT("Settings applied")), false);
}

void SExoMainMenu::SyncPageState()
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	UWorld* World = U->GetWorld();
	const bool bPauseSearch = U->GetState() == EExoUIState::Paused;
	if (World && bPauseSearch && !bLastPauseSearch && ActiveField != EField::None)
	{
		ActiveField = EField::None;
	}
	bLastPauseSearch = bPauseSearch;

	const EExoUIState St = U->GetState();
	const EExoMainMenuPage Page = U->GetMenuPage();
	if (St != LastState || Page != LastPage)
	{
		LastState = St;
		LastPage = Page;
		OnPageEntered(St, Page);
	}
}

void SExoMainMenu::OnPageEntered(EExoUIState NewState, EExoMainMenuPage NewPage)
{
	UExoUISubsystem* U = UI.Get();
	ActiveSlider = ESlider::None;
	ActiveField = EField::None;
	ClearPressed();
	NoticeText.Reset();
	Hits.Reset();
	if (!U)
	{
		return;
	}

	if (NewPage == EExoMainMenuPage::Saves && NewState != EExoUIState::Paused)
	{
		U->RefreshSaves();
		SaveScroll = 0.0f;
		SelectedSave = U->GetSaves().Num() > 0 ? 1 : 0;
		// Stage 5.3: the world-seed editor lives in the «Новый мир» row. Initialise the shared SeedText once
		// (default = UExoWorldSettings::WorldSeed); afterwards the remembered value is kept.
		if (!bSeedInit)
		{
			SeedText = FString::FromInt(UExoWorldSettings::Get()->WorldSeed);
			bSeedInit = true;
		}
	}
	else if (NewPage == EExoMainMenuPage::Settings)
	{
		SyncDraftFromUI();
		SettingsScroll = 0.0f; // Stage 5.6: Graphics page opens scrolled to the top
	}
	else if (NewPage == EExoMainMenuPage::Network)
	{
		// SeedText is shared with the Saves page seed editor: keep the remembered seed (initialise from the settings
		// seed the first time either page is opened).
		if (!bSeedInit)
		{
			SeedText = FString::FromInt(UExoWorldSettings::Get()->WorldSeed);
			bSeedInit = true;
		}
		SlotText = TEXT("MP_Server");
		ActiveField = EField::None;
		// Stage 5.6: refresh the local save list for «Создать сервер из сохранённого мира».
		U->RefreshSaves();
		SelectedNetSave = -1;
		NetSaveScroll = 0.0f;
	}
	else if (NewPage == EExoMainMenuPage::Character)
	{
		NameText = GetProfileName();
		AccentIndex = 0;
		if (AExoPlayerController* PC = U->GetExoPC())
		{
			if (const UExoProfileComponent* Profile = PC->GetProfile())
			{
				AccentIndex = static_cast<uint8>(Profile->AccentIndex % FMath::Max(1, ExoUI::NumAccents()));
			}
		}
	}
}

void SExoMainMenu::CycleControl(int32 ControlId, int32 Dir)
{
	UExoUISubsystem* U = UI.Get();
	switch (ControlId)
	{
	case 0: // resolution
		if (ResList.Num() > 0)
		{
			Draft.ResIdx = (Draft.ResIdx + Dir + ResList.Num()) % ResList.Num();
		}
		break;
	case 1: // window mode
		Draft.WindowMode = (Draft.WindowMode + Dir + 3) % 3;
		break;
	case 2: // Stage 5.6: shadow level 0 Off / 1 Low / 2 Medium / 3 High
		Draft.Shadow = (Draft.Shadow + Dir + 4) % 4;
		Draft.bMinimumPreset = false;
		break;
	case 3: // Stage 5.6: FPS cap (Off / 30 / 60 / 75 / 90 / 120 / 144 / 165 / 240)
	{
		const TArray<int32>& Opts = ExoGraphics::MaxFPSOptions();
		int32 Idx = Opts.IndexOfByKey(Draft.MaxFPS);
		Idx = (FMath::Max(0, Idx) + Dir + Opts.Num()) % Opts.Num();
		Draft.MaxFPS = Opts[Idx];
		Draft.bMinimumPreset = false;
		break;
	}
	case 4: // Stage 5.6: anti-aliasing mode 0 Off / 1 FXAA / 2 TAA / 3 TSR
		Draft.AA = (Draft.AA + Dir + 4) % 4;
		Draft.bMinimumPreset = false;
		break;
	case 5: // Stage 5.6: clouds 0 Off / 1 Lite / 2 Full
		Draft.Clouds = (Draft.Clouds + Dir + 3) % 3;
		Draft.bMinimumPreset = false;
		break;
	case 6: // Stage 5.6: water quality 0..3
		Draft.WaterQuality = (Draft.WaterQuality + Dir + 4) % 4;
		Draft.bMinimumPreset = false;
		break;
	default:
		break;
	}
}

void SExoMainMenu::ApplySliderValue(int32 SliderId, float T)
{
	const float ClampedT = FMath::Clamp(T, 0.0f, 1.0f);
	switch (static_cast<ESlider>(SliderId))
	{
	case ESlider::ViewDistance:
		// Stage 5.6: 0.20..1.50 (0.20 = 20 % view distance scale for weak PCs).
		Draft.ViewDistance = FMath::Clamp(FMath::RoundToFloat((0.2f + ClampedT * 1.3f) * 100.0f) / 100.0f, 0.2f, 1.5f);
		Draft.bMinimumPreset = false;
		break;
	case ESlider::FOV:
		Draft.FOV = static_cast<float>(FMath::Clamp(FMath::RoundToInt(80.0f + ClampedT * 30.0f), 80, 110));
		break;
	case ESlider::Volume:
		Draft.Volume = static_cast<float>(FMath::Clamp(FMath::RoundToInt(ClampedT * 100.0f), 0, 100));
		break;
	case ESlider::MouseSensitivity:
		// 0.20..3.00 in 0.05 steps (40 steps across the track).
		Draft.MouseSensitivity = FMath::Clamp(FMath::RoundToFloat((0.2f + ClampedT * 2.8f) * 20.0f) / 20.0f, 0.2f, 3.0f);
		break;
	case ESlider::ScreenPercentage:
		// Stage 5.6: 50..100 % render scale.
		Draft.ScreenPercentage = FMath::Clamp(FMath::RoundToInt(50.0f + ClampedT * 50.0f), 50, 100);
		Draft.bMinimumPreset = false;
		break;
	case ESlider::FarTerrainDistance:
		// Stage 5.6: 400..4000 m in 100 m steps.
		Draft.FarTerrainDistance = static_cast<float>(FMath::Clamp(FMath::RoundToInt((400.0f + ClampedT * 3600.0f) / 100.0f) * 100, 400, 4000));
		Draft.bMinimumPreset = false;
		break;
	case ESlider::GrassDensity:
		// Stage 5.6: grass + shrubs density 0..100 % (0 = fully off).
		Draft.GrassDensity = FMath::Clamp(FMath::RoundToFloat(ClampedT * 100.0f) / 100.0f, 0.0f, 1.0f);
		Draft.bMinimumPreset = false;
		break;
	default:
		break;
	}
}

void SExoMainMenu::ApplySliderFromMouse(const FHit& Hit, float LocalX)
{
	const float TrackLeft = Hit.Rect.Left + 12.0f * LastScale;
	const float TrackW = FMath::Max(1.0f, (Hit.Rect.Right - Hit.Rect.Left) - 24.0f * LastScale);
	ApplySliderValue(Hit.Param, (LocalX - TrackLeft) / TrackW);
}

void SExoMainMenu::HandleClick(const FHit& Hit)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const EExoUIState St = U->GetState();
	const EExoMainMenuPage BackPage = St == EExoUIState::Paused ? EExoMainMenuPage::Pause : EExoMainMenuPage::Root;

	switch (Hit.Type)
	{
	case EHit::RootBtn:
		switch (Hit.Param)
		{
		case 0: U->ContinueGame(); break;
		case 1: U->SetMainMenuPage(EExoMainMenuPage::Saves); break;
		case 2: U->SetMainMenuPage(EExoMainMenuPage::Network); break;
		case 3: U->SetMainMenuPage(EExoMainMenuPage::Settings); break;
		case 4: U->SetMainMenuPage(EExoMainMenuPage::Character); break;
		case 5: U->QuitToDesktop(); break;
		default: break;
		}
		break;

	case EHit::CloseBtn:
	case EHit::BackBtn:
		ActiveField = EField::None;
		U->SetMainMenuPage(BackPage);
		break;

	case EHit::PauseBtn:
		ActiveField = EField::None;
		switch (Hit.Param)
		{
		case 0: U->ResumeFromPause(); break;
		case 1: U->SetMainMenuPage(EExoMainMenuPage::Settings); break;
		case 2: U->SetMainMenuPage(EExoMainMenuPage::Character); break;
		case 3: U->QuitToMainMenu(); break;
		case 4: U->QuitToDesktop(); break;
		case 5: U->HostCurrentWorldAsLan(); break; // Stage 5.6: standalone only (button is hidden in network sessions)
		default: break;
		}
		break;

	case EHit::NetSaveEntry: // Stage 5.6: select a saved local world on the Multiplayer page
	{
		const int32 NumSaves = U->GetSaves().Num();
		SelectedNetSave = (Hit.Param >= 0 && Hit.Param < NumSaves) ? Hit.Param : -1;
		break;
	}
	case EHit::NetHostSavedBtn: // Stage 5.6: host the selected saved world as a listen server
	{
		const TArray<FExoSaveInfo>& Saves = U->GetSaves();
		if (SelectedNetSave >= 0 && Saves.IsValidIndex(SelectedNetSave))
		{
			const FString Slot = Saves[SelectedNetSave].Slot;
			ActiveField = EField::None;
			SetNotice(LocalizedKey(TEXT("Запуск сервера…"), TEXT("Starting server…")), false);
			U->HostSavedWorld(Slot);
		}
		else
		{
			SetNotice(LocalizedKey(TEXT("Выберите сохранённый мир из списка"), TEXT("Select a saved world from the list")), true);
		}
		break;
	}

	case EHit::SaveEntry:
	{
		const int32 Total = 1 + U->GetSaves().Num();
		SelectedSave = FMath::Clamp(Hit.Param, 0, FMath::Max(0, Total - 1));
		break;
	}
	case EHit::SaveDelete:
	{
		const TArray<FExoSaveInfo>& Saves = U->GetSaves();
		if (SelectedSave >= 1 && Saves.IsValidIndex(SelectedSave - 1))
		{
			const FString Slot = Saves[SelectedSave - 1].Slot;
			U->DeleteSave(Slot);
			U->RefreshSaves();
			SelectedSave = U->GetSaves().Num() > 0 ? FMath::Min(SelectedSave, U->GetSaves().Num()) : 0;
			SaveScroll = FMath::Max(0.0f, SaveScroll); // PaintSaves clamps to the new pixel range
			SetNotice(LocStr(TEXT("Сохранение «%s» удалено"), TEXT("Save \"%s\" deleted"), Slot), false);
		}
		break;
	}
	case EHit::SeedRandom:
		ApplyRandomSeed();
		break;
	case EHit::SavePrimary:
	{
		const TArray<FExoSaveInfo>& Saves = U->GetSaves();
		if (SelectedSave == 0)
		{
			StartNewWorldFromSeed();
		}
		else if (Saves.IsValidIndex(SelectedSave - 1))
		{
			U->LoadSave(Saves[SelectedSave - 1].Slot);
		}
		break;
	}

	case EHit::SettingsCat:
		Draft.Category = FMath::Clamp(Hit.Param, 0, 4);
		SettingsScroll = 0.0f;
		ActiveField = EField::None;
		break;
	case EHit::QualityChip:
		// Stage 5.6: the chip fills every graphics draft value with that preset's defaults (Low 0.5 / TAA / low shadows,
		// Medium 0.6 / TAA / medium shadows, High & Ultra 1.0 / TSR / high shadows, ...); controls can be tuned afterwards.
		ApplyPresetToDraft(FMath::Clamp(Hit.Param, 0, 3), false);
		break;
	case EHit::PresetMin:
		// Stage 5.6: one-click «Минимум (слабый ПК)» — everything off / minimum except resolution (Quality = Low).
		ApplyPresetToDraft(0, true);
		break;
	case EHit::CyclerPrev:
		CycleControl(Hit.Param, -1);
		break;
	case EHit::CyclerNext:
		CycleControl(Hit.Param, 1);
		break;
	case EHit::Toggle:
		switch (Hit.Param)
		{
		case TgVSync:      Draft.VSync = Draft.VSync ? 0 : 1; break;
		case TgLumenGI:    Draft.LumenGI = Draft.LumenGI ? 0 : 1; break;
		case TgReflections: Draft.Reflections = Draft.Reflections ? 0 : 1; break;
		case TgBloom:      Draft.Bloom = Draft.Bloom ? 0 : 1; break;
		case TgMotionBlur: Draft.MotionBlur = Draft.MotionBlur ? 0 : 1; break;
		case TgLensFlare:  Draft.LensFlare = Draft.LensFlare ? 0 : 1; break;
		case TgMountainFog: Draft.MountainFog = Draft.MountainFog ? 0 : 1; break;
		case TgSkyBodies:  Draft.SkyBodies = Draft.SkyBodies ? 0 : 1; break;
		case TgWaterMist:  Draft.WaterMist = Draft.WaterMist ? 0 : 1; break;
		case TgFarTerrain: Draft.FarTerrain = Draft.FarTerrain ? 0 : 1; break;
		case TgAnimations: Draft.Animations = Draft.Animations ? 0 : 1; break;
		default: break;
		}
		Draft.bMinimumPreset = false;
		break;
	case EHit::LangChip:
		ExoLoc::SetLanguage(Hit.Param == 1 ? EExoLanguage::English : EExoLanguage::Russian);
		break;
	case EHit::SettingsReset:
		ResetDraft();
		break;
	case EHit::SettingsApply:
		ApplyDraft();
		break;

	case EHit::TextField:
		ActiveField = static_cast<EField>(Hit.Param);
		CaretPhaseStart = FPlatformTime::Seconds();
		// Clicking the «Сид мира» field on the Saves page also selects the «Новый мир» row (so the preview column and
		// the footer button «Создать мир» refer to the new world being configured).
		if (ActiveField == EField::Seed && U->GetMenuPage() == EExoMainMenuPage::Saves && U->GetState() != EExoUIState::Paused)
		{
			SelectedSave = 0;
		}
		break;

	case EHit::HostBtn:
	{
		uint32 Seed = static_cast<uint32>(UExoWorldSettings::Get()->WorldSeed);
		const FString Trimmed = SeedText.TrimStartAndEnd();
		if (!Trimmed.IsEmpty())
		{
			const int64 Parsed = FCString::Atoi64(*Trimmed);
			if (Parsed >= 0)
			{
				Seed = static_cast<uint32>(FMath::Min<int64>(Parsed, static_cast<int64>(MAX_uint32)));
			}
		}
		const FString Slot = SlotText.TrimStartAndEnd().IsEmpty() ? FString(TEXT("MP_Server")) : SlotText.TrimStartAndEnd();
		ActiveField = EField::None;
		SetNotice(LocalizedKey(TEXT("Запуск сервера…"), TEXT("Starting server…")), false);
		U->HostGame(Seed, Slot);
		break;
	}
	case EHit::JoinBtn:
	{
		const FString Addr = IpText.TrimStartAndEnd();
		ActiveField = EField::None;
		if (Addr.IsEmpty())
		{
			SetNotice(LocalizedKey(TEXT("Введите адрес сервера, например 127.0.0.1:7777"), TEXT("Enter a server address, e.g. 127.0.0.1:7777")), true);
		}
		else
		{
			SetNotice(LocalizedKey(TEXT("Подключение…"), TEXT("Connecting…")), false);
			U->JoinGame(Addr);
		}
		break;
	}

	case EHit::AccentSwatch:
		AccentIndex = static_cast<uint8>(FMath::Clamp(Hit.Param, 0, ExoUI::NumAccents() - 1));
		break;
	case EHit::CharSave:
		U->ApplyCharacterProfile(NameText, AccentIndex);
		SetNotice(LocalizedKey(TEXT("Профиль сохранён"), TEXT("Profile saved")), false);
		break;

	default:
		break;
	}
}

// ============================================================================ paint entry

int32 SExoMainMenu::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	SExoMainMenu* Self = const_cast<SExoMainMenu*>(this);
	Self->Paint(AllottedGeometry, OutDrawElements, LayerId);
	return LayerId + 1;
}

void SExoMainMenu::Paint(const FGeometry& Geo, FSlateWindowElementList& Out, int32 LayerId)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	SyncPageState();

	const FVector2D LocalSize = Geo.GetLocalSize();
	const float S = static_cast<float>(ExoUI::Scale(LocalSize));
	const float W = static_cast<float>(LocalSize.X);
	const float H = static_cast<float>(LocalSize.Y);
	if (W < 8.0f || H < 8.0f)
	{
		return;
	}
	LastScale = S;
	Hits.Reset();

	const FCtx C{ Out, Geo, S, W, H, LayerId };
	const EExoUIState St = U->GetState();
	const EExoMainMenuPage Page = U->GetMenuPage();

	if (St == EExoUIState::Paused && Page == EExoMainMenuPage::Pause)
	{
		PaintPause(C);
		return;
	}
	if (Page == EExoMainMenuPage::Root)
	{
		PaintRoot(C);
		return;
	}

	// Sub-pages share the same backdrop + chrome.
	DrawSubpageBackdrop(C);
	const float PW = 1420.0f * S;
	const float PH = 830.0f * S;
	const float PX = (W - PW) * 0.55f;
	const float PY = (H - PH) * 0.5f;
	const float FY = PY + PH - 92.0f * S;

	switch (Page)
	{
	case EExoMainMenuPage::Saves: PaintSaves(C, PX, PY, PW, PH, FY); break;
	case EExoMainMenuPage::Settings: PaintSettings(C, PX, PY, PW, PH, FY); break;
	case EExoMainMenuPage::Network: PaintNetwork(C, PX, PY, PW, PH, FY); break;
	case EExoMainMenuPage::Character: PaintCharacter(C, PX, PY, PW, PH, FY); break;
	default: break;
	}
}

// ============================================================================ shared widgets

void SExoMainMenu::DrawLogo(const FCtx& C, float X, float Y, float Em, bool bArc) const
{
	const FString Left = TEXT("Exo");
	const FString Right = TEXT("World");
	const float Wl = DlgTextW(Left, Em, true);
	const float Wr = DlgTextW(Right, Em, true);
	const float Tight = Em * 0.03f;
	DlgText(C, X, Y, Em, Left, ExoUI::ColText, true, 0.0f, true);
	DlgText(C, X + Wl - Tight, Y, Em, Right, ExoUI::ColAccent, true, 0.0f, true);
	if (bArc)
	{
		const float TotalW = Wl + Wr - Tight;
		const float CapTop = Y + Em * 0.215f;
		const float Ax0 = X + TotalW * 0.105f;
		const float Ax1 = X + TotalW * 0.60f;
		const float Acx = (Ax0 + Ax1) * 0.5f;
		const float Rx = (Ax1 - Ax0) * 0.5f;
		const float Ry = Em * 0.30f;
		const float Acy = CapTop + Em * 0.11f;
		TArray<FVector2D> Pts;
		Pts.Reserve(28);
		for (int32 i = 0; i <= 26; ++i)
		{
			const float Ang = FMath::DegreesToRadians(FMath::Lerp(200.0f, 340.0f, static_cast<float>(i) / 26.0f));
			Pts.Add(FVector2D(Acx + FMath::Cos(Ang) * Rx, Acy + FMath::Sin(Ang) * Ry));
		}
		const FCtx C2{ C.Out, C.Geo, C.S, C.W, C.H, C.Layer + 1 };
		ExoUI::DrawLines(C2.Out, C2.Layer, C2.Geo, Pts, ExoUI::ColAccent, FMath::Max(2.0f, Em * 0.055f), false);
	}
}

void SExoMainMenu::DrawPanelChrome(const FCtx& C, float PX, float PY, float PW, float PH, const TCHAR* IconId, const FString& Title)
{
	const float S = C.S;
	DlgShadow(C, PX, PY, PW, PH, 18.0f * S, 30.0f * S, 0.60f);
	DlgRound(C, PX, PY, PW, PH, 18.0f * S, FLinearColor(0.040f, 0.045f, 0.056f, 0.90f), WhiteA(0.10f), 1.0f);
	// subtle top sheen (rounded so it never pokes past the panel corners)
	DlgGrad(C, PX + 1.0f, PY + 1.0f, PW - 2.0f, 84.0f * S, WhiteA(0.05f), WhiteA(0.0f), true, 17.0f * S);

	const int32 FgLayer = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };
	DlgIcon(F, PX + 46.0f * S, PY + 42.0f * S, 28.0f * S, IconId, ExoUI::ColAccent, 2.0f * S);
	DlgTextMid(F, PX + 76.0f * S, PY + 42.0f * S, 27.0f * S, Title, ExoUI::ColText, true);
	DlgRect(F, PX + 1.0f, PY + 81.0f * S, PW - 2.0f, 1.0f, WhiteA(0.08f));

	const float CB = 44.0f * S;
	const float CX = PX + PW - 26.0f * S - CB;
	const float CY = PY + 20.0f * S;
	const bool bHover = IsHover(CX, CY, CB, CB);
	if (bHover)
	{
		DlgRound(F, CX, CY, CB, CB, 10.0f * S, WhiteA(0.08f));
	}
	DlgIcon(F, CX + CB * 0.5f, CY + CB * 0.5f, 20.0f * S, TEXT("close"), bHover ? ExoUI::ColText : ExoUI::ColTextDim, 2.0f * S);
	AddHit(CX, CY, CB, CB, EHit::CloseBtn, 0);
}

void SExoMainMenu::DrawMenuButton(const FCtx& C, float X, float Y, float Wd, float Ht, const TCHAR* IconId, const FString& Label,
	bool bPrimary, bool bEnabled, bool bHover, float FontPx)
{
	const float S = C.S;
	const float R = 8.0f * S;
	const int32 FgLayer = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };

	FLinearColor TextCol = ExoUI::ColText;
	FLinearColor IconCol = ExoUI::ColText;
	if (bPrimary)
	{
		if (!bEnabled)
		{
			DlgRound(C, X, Y, Wd, Ht, R, WhiteA(0.04f), WhiteA(0.06f), 1.0f);
			TextCol = WhiteA(0.32f);
			IconCol = WhiteA(0.32f);
		}
		else
		{
			DlgShadow(C, X, Y, Wd, Ht, R, 9.0f * S, bHover ? 0.45f : 0.30f);
			const FLinearColor A = bHover ? FLinearColor(1.0f, 0.60f, 0.22f, 1.0f) : FLinearColor(1.0f, 0.53f, 0.15f, 1.0f);
			const FLinearColor B = bHover ? FLinearColor(0.98f, 0.45f, 0.08f, 1.0f) : FLinearColor(0.93f, 0.39f, 0.03f, 1.0f);
			DlgGrad(C, X, Y, Wd, Ht, A, B, true, R);
			DlgRound(C, X, Y, Wd, Ht, R, FLinearColor::Transparent, WhiteA(0.20f), 1.0f);
			TextCol = FLinearColor(1.0f, 1.0f, 1.0f, 1.0f);
			IconCol = FLinearColor(1.0f, 1.0f, 1.0f, 1.0f);
		}
	}
	else
	{
		const FLinearColor Fill = bHover && bEnabled ? FLinearColor(0.15f, 0.17f, 0.21f, 0.82f) : FLinearColor(0.055f, 0.063f, 0.078f, 0.72f);
		const FLinearColor Border = bHover && bEnabled ? WhiteA(0.22f) : WhiteA(0.09f);
		DlgRound(C, X, Y, Wd, Ht, R, bEnabled ? Fill : FLinearColor(Fill.R, Fill.G, Fill.B, 0.45f), Border, 1.0f);
		if (!bEnabled)
		{
			TextCol = WhiteA(0.32f);
			IconCol = WhiteA(0.28f);
		}
		else if (bHover)
		{
			TextCol = FLinearColor::White;
			IconCol = FLinearColor::White;
		}
		else
		{
			IconCol = FLinearColor(0.82f, 0.84f, 0.88f, 1.0f);
		}
	}

	const float IconCX = X + 28.0f * S;
	const float IconCY = Y + Ht * 0.5f;
	DlgIcon(F, IconCX, IconCY, 20.0f * S, IconId, IconCol, 1.9f * S);
	DlgTextMid(F, X + 58.0f * S, IconCY, FontPx, Label, TextCol, true);
	if (bPrimary && bEnabled)
	{
		// small chevron on the right edge for hierarchy
		DlgIcon(F, X + Wd - 22.0f * S, IconCY, 14.0f * S, TEXT("chevron_right"), WhiteA(0.85f), 2.0f * S);
	}
}

void SExoMainMenu::DrawFooterButton(const FCtx& C, float X, float Y, float Wd, float Ht, const TCHAR* IconId, const FString& Label,
	bool bPrimary, bool bEnabled, bool bHover, float FontPx)
{
	DrawMenuButton(C, X, Y, Wd, Ht, IconId, Label, bPrimary, bEnabled, bHover, FontPx);
}

void SExoMainMenu::DrawSubpageBackdrop(const FCtx& C)
{
	UExoUISubsystem* U = UI.Get();
	const float S = C.S, W = C.W, H = C.H;
	if (U && U->GetState() == EExoUIState::Paused)
	{
		DlgRect(C, 0.0f, 0.0f, W, H, FLinearColor(0.015f, 0.02f, 0.03f, 0.62f));
	}
	// Left + bottom darkening so the world stays visible on the right but text is always readable.
	DlgGrad(C, 0.0f, 0.0f, W * 0.56f, H, FLinearColor(0.012f, 0.016f, 0.025f, 0.80f), BlackA(0.0f), false, 0.0f);
	DlgGrad(C, 0.0f, H * 0.66f, W, H * 0.34f, BlackA(0.0f), BlackA(0.50f), true, 0.0f);
	DlgGrad(C, 0.0f, 0.0f, W, H * 0.16f, BlackA(0.32f), BlackA(0.0f), true, 0.0f);

	const int32 FgLayer = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };

	// Compact brand mark top-left.
	const float Em = 40.0f * S;
	const float LX = 44.0f * S;
	const float LY = 40.0f * S;
	DlgText(F, LX, LY, Em, TEXT("Exo"), ExoUI::ColText, true, 0.0f, true);
	const float Wl = DlgTextW(TEXT("Exo"), Em, true);
	DlgText(F, LX + Wl - Em * 0.03f, LY, Em, TEXT("World"), ExoUI::ColAccent, true, 0.0f, true);

	// Bottom-left hint: [Esc] Назад + version.
	const float VY = H - 46.0f * S;
	DlgText(F, LX, VY, 15.0f * S, TEXT("v0.10.4"), ExoUI::ColTextFaint, false, 0.0f, true);

	const FString Back = LocalizedKey(TEXT("Назад"), TEXT("Back"));
	const float EscH = 30.0f * S;
	const float EscW = 52.0f * S;
	const float KeyY = VY - 44.0f * S;
	DlgRound(F, LX, KeyY, EscW, EscH, 7.0f * S, FLinearColor(0.06f, 0.07f, 0.09f, 0.78f), WhiteA(0.16f), 1.0f);
	DlgTextMid(F, LX + EscW * 0.5f, KeyY + EscH * 0.5f, 15.0f * S, TEXT("Esc"), ExoUI::ColText, true, 0.5f, true);
	DlgTextMid(F, LX + EscW + 12.0f * S, KeyY + EscH * 0.5f, 17.0f * S, Back, ExoUI::ColTextDim, false, 0.0f, true);
}

void SExoMainMenu::DrawNotice(const FCtx& C, float CenterX, float CenterY)
{
	const double Now = FPlatformTime::Seconds();
	if (NoticeText.IsEmpty() || Now > NoticeUntil)
	{
		return;
	}
	const float S = C.S;
	const float Alpha = FMath::Clamp(static_cast<float>(NoticeUntil - Now) / 0.4f, 0.0f, 1.0f);
	const float FontPx = 18.0f * S;
	const float TW = DlgTextW(NoticeText, FontPx, true);
	const float PW = TW + 64.0f * S;
	const float PH = 44.0f * S;
	const int32 FgLayer = C.Layer + 2;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };
	const FLinearColor Accent = bNoticeError ? ExoUI::ColRed : ExoUI::ColGreen;
	DlgShadow(F, CenterX - PW * 0.5f, CenterY - PH * 0.5f, PW, PH, PH * 0.5f, 12.0f * S, 0.45f * Alpha);
	DlgRound(F, CenterX - PW * 0.5f, CenterY - PH * 0.5f, PW, PH, PH * 0.5f, FLinearColor(0.035f, 0.04f, 0.05f, 0.95f * Alpha), MulA(Accent, 0.55f * Alpha), 1.5f);
	DlgCircle(F, CenterX - PW * 0.5f + 22.0f * S, CenterY, 5.0f * S, MulA(Accent, Alpha));
	DlgTextMid(F, CenterX + 10.0f * S, CenterY, FontPx, NoticeText, MulA(ExoUI::ColText, Alpha), true, 0.5f);
}

void SExoMainMenu::DrawField(const FCtx& C, float X, float Y, float Wd, float Ht, EField Field, const FString& Value, const FString& Placeholder, float FontPx)
{
	const float S = C.S;
	const bool bActive = ActiveField == Field;
	const bool bHover = IsHover(X, Y, Wd, Ht);
	const int32 FgLayer = C.Layer + 2;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };

	DlgRound(C, X, Y, Wd, Ht, 10.0f * S, FLinearColor(0.02f, 0.025f, 0.032f, 0.72f),
		bActive ? ExoUI::ColAccent : (bHover ? WhiteA(0.24f) : WhiteA(0.10f)), bActive ? 2.0f : 1.0f);

	const float PadX = 16.0f * S;
	const float MaxTextW = Wd - PadX * 2.0f - 6.0f * S;
	const float MidY = Y + Ht * 0.5f;
	if (Value.IsEmpty())
	{
		DlgTextMid(F, X + PadX, MidY, FontPx, Placeholder, ExoUI::ColTextFaint);
	}
	else
	{
		FString Shown = Value;
		while (Shown.Len() > 1 && DlgTextW(Shown, FontPx, false) > MaxTextW)
		{
			Shown.RightChopInline(1);
		}
		DlgTextMid(F, X + PadX, MidY, FontPx, Shown, ExoUI::ColText);
		if (bActive)
		{
			const double Phase = FMath::Fmod(FPlatformTime::Seconds() - CaretPhaseStart, 1.06);
			if (Phase < 0.56)
			{
				const float CaretX = X + PadX + DlgTextW(Shown, FontPx, false) + 2.0f * S;
				DlgRect(F, CaretX, MidY - FontPx * 0.62f, 2.0f * S, FontPx * 1.24f, ExoUI::ColAccent);
			}
		}
	}
	if (Value.IsEmpty() && bActive)
	{
		const double Phase = FMath::Fmod(FPlatformTime::Seconds() - CaretPhaseStart, 1.06);
		if (Phase < 0.56)
		{
			DlgRect(F, X + PadX, MidY - FontPx * 0.62f, 2.0f * S, FontPx * 1.24f, ExoUI::ColAccent);
		}
	}
	AddHit(X, Y, Wd, Ht, EHit::TextField, static_cast<int32>(Field));
}

void SExoMainMenu::DrawCycler(const FCtx& C, float X, float Y, float Wd, float Ht, int32 ControlId, const FString& Value, float FontPx)
{
	const float S = C.S;
	const bool bHoverBox = IsHover(X, Y, Wd, Ht);
	const bool bHoverL = IsHover(X, Y, 48.0f * S, Ht);
	const bool bHoverR = IsHover(X + Wd - 48.0f * S, Y, 48.0f * S, Ht);
	const int32 FgLayer = C.Layer + 2;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };

	DlgRound(C, X, Y, Wd, Ht, 10.0f * S, FLinearColor(0.05f, 0.058f, 0.072f, 0.72f),
		bHoverBox ? WhiteA(0.22f) : WhiteA(0.10f), 1.0f);
	// left / right chevrons
	const float MidY = Y + Ht * 0.5f;
	const FLinearColor ColL = bHoverL ? ExoUI::ColText : ExoUI::ColTextDim;
	const FLinearColor ColR = bHoverR ? ExoUI::ColText : ExoUI::ColTextDim;
	DlgIcon(F, X + 24.0f * S, MidY, 15.0f * S, TEXT("back"), ColL, 2.0f * S);
	DlgIcon(F, X + Wd - 24.0f * S, MidY, 15.0f * S, TEXT("chevron_right"), ColR, 2.0f * S);
	const FString Label = ExoUI::Ellipsize(Value, FontPx, true, Wd - 100.0f * S);
	DlgTextMid(F, X + Wd * 0.5f, MidY, FontPx, Label, ExoUI::ColText, true, 0.5f);
	AddHit(X, Y, 44.0f * S, Ht, EHit::CyclerPrev, ControlId);
	AddHit(X + Wd - 44.0f * S, Y, 44.0f * S, Ht, EHit::CyclerNext, ControlId);
	AddHit(X + 44.0f * S, Y, Wd - 88.0f * S, Ht, EHit::CyclerNext, ControlId);
}

void SExoMainMenu::DrawSliderRow(const FCtx& C, float LabelX, float TrackX, float TrackW, float ValueRightX, float CenterY, ESlider SliderId, const FString& Label, float Value01, const FString& ValueText)
{
	const float S = C.S;
	const int32 FgLayer = C.Layer + 2;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };
	const float LabelPx = 19.0f * S;
	const float ValPx = 18.0f * S;

	DlgTextMid(F, LabelX, CenterY, LabelPx, Label, ExoUI::ColText, false);
	DlgTextMid(F, ValueRightX, CenterY, ValPx, ValueText, ExoUI::ColText, true, 1.0f);

	const float T = FMath::Clamp(Value01, 0.0f, 1.0f);
	const float TrackH = 6.0f * S;
	const float TrackY = CenterY - TrackH * 0.5f;
	const float ThumbX = TrackX + TrackW * T;
	const bool bHover = IsHover(TrackX - 12.0f * S, CenterY - 18.0f * S, TrackW + 24.0f * S, 36.0f * S) || ActiveSlider == SliderId;

	DlgRound(F, TrackX, TrackY, TrackW, TrackH, TrackH * 0.5f, WhiteA(0.13f));
	if (T > 0.001f)
	{
		DlgRound(F, TrackX, TrackY, FMath::Max(TrackH, TrackW * T), TrackH, TrackH * 0.5f, ExoUI::ColAccent);
	}
	const float ThumbR = (bHover ? 10.0f : 9.0f) * S;
	DlgCircle(F, ThumbX, CenterY, ThumbR + 3.0f * S, MulA(ExoUI::ColAccent, 0.25f));
	DlgCircle(F, ThumbX, CenterY, ThumbR, bHover ? ExoUI::ColAccentHi : ExoUI::ColAccent);
	DlgCircle(F, ThumbX, CenterY, ThumbR * 0.42f, WhiteA(0.95f));

	AddHit(TrackX - 12.0f * S, CenterY - 18.0f * S, TrackW + 24.0f * S, 36.0f * S, EHit::Slider, static_cast<int32>(SliderId));
}

void SExoMainMenu::DrawToggle(const FCtx& C, float RightX, float CenterY, bool bOn, const FString& ValueText, int32 ToggleId)
{
	const float S = C.S;
	const int32 FgLayer = C.Layer + 2;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };
	const float PW = 58.0f * S;
	const float PH = 30.0f * S;
	const float PX = RightX - PW;
	const float PY = CenterY - PH * 0.5f;
	const bool bHover = IsHover(PX - 130.0f * S, CenterY - 20.0f * S, 130.0f * S + PW, 40.0f * S);

	DlgRound(F, PX, PY, PW, PH, PH * 0.5f, bOn ? ExoUI::ColAccent : WhiteA(bHover ? 0.24f : 0.16f));
	if (bOn)
	{
		DlgRound(F, PX, PY, PW, PH, PH * 0.5f, ExoUI::ColAccentHi, WhiteA(0.25f), 1.0f);
	}
	const float KnobX = bOn ? (PX + PW - PH * 0.5f) : (PX + PH * 0.5f);
	DlgCircle(F, KnobX, CenterY, 11.0f * S, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
	DlgTextMid(F, PX - 16.0f * S, CenterY, 18.0f * S, ValueText, bHover ? ExoUI::ColText : ExoUI::ColTextDim, true, 1.0f);
	AddHit(PX - 130.0f * S, CenterY - 20.0f * S, 130.0f * S + PW, 40.0f * S, EHit::Toggle, ToggleId);
}

void SExoMainMenu::DrawChipButton(const FCtx& C, float X, float Y, float Wd, float Ht, const FString& Label, bool bActive, bool bHover, float FontPx)
{
	const float S = C.S;
	const float R = 9.0f * S;
	const int32 FgLayer = C.Layer + 2;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };
	if (bActive)
	{
		DlgGrad(C, X, Y, Wd, Ht, FLinearColor(1.0f, 0.55f, 0.17f, 1.0f), FLinearColor(0.93f, 0.39f, 0.03f, 1.0f), true, R);
		DlgRound(C, X, Y, Wd, Ht, R, FLinearColor::Transparent, WhiteA(0.22f), 1.0f);
		DlgTextMid(F, X + Wd * 0.5f, Y + Ht * 0.5f, FontPx, Label, FLinearColor::White, true, 0.5f);
	}
	else
	{
		DlgRound(C, X, Y, Wd, Ht, R, bHover ? FLinearColor(0.15f, 0.17f, 0.21f, 0.85f) : FLinearColor(0.055f, 0.063f, 0.078f, 0.78f), bHover ? WhiteA(0.22f) : WhiteA(0.10f), 1.0f);
		DlgTextMid(F, X + Wd * 0.5f, Y + Ht * 0.5f, FontPx, Label, bHover ? ExoUI::ColText : ExoUI::ColTextDim, !bHover ? false : true, 0.5f);
	}
}

// ============================================================================ root page

void SExoMainMenu::PaintRoot(const FCtx& C)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const float S = C.S, W = C.W, H = C.H;
	const int32 FgLayer = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, FgLayer };

	// Dark glass gradient over the live world on the left + bottom vignette.
	DlgGrad(C, 0.0f, 0.0f, W * 0.64f, H, FLinearColor(0.012f, 0.016f, 0.026f, 0.88f), BlackA(0.0f), false, 0.0f);
	DlgGrad(C, 0.0f, H * 0.58f, W, H * 0.42f, BlackA(0.0f), BlackA(0.55f), true, 0.0f);
	DlgGrad(C, 0.0f, 0.0f, W, H * 0.20f, BlackA(0.36f), BlackA(0.0f), true, 0.0f);

	// ---- buttons block (anchored bottom-left, like the reference)
	const float X0 = 46.0f * S;
	const float BtnW = 292.0f * S;
	const float BtnH = 50.0f * S;
	const float Gap = 9.0f * S;
	const int32 NumBtns = 6;
	const float BlockH = NumBtns * BtnH + (NumBtns - 1) * Gap;
	const float BtnsY = H - 148.0f * S - BlockH;

	// ---- logo
	const float LogoEm = 90.0f * S;
	DrawLogo(F, X0 - 6.0f * S, BtnsY - 110.0f * S, LogoEm, true);

	// ---- profile chip above the version
	const FString ProfileName = GetProfileName();
	const float Pyr = H - 82.0f * S;
	DlgCircle(F, X0 + 14.0f * S, Pyr, 15.0f * S, FLinearColor(0.07f, 0.08f, 0.10f, 0.78f), WhiteA(0.12f), 1.0f);
	DlgIcon(F, X0 + 14.0f * S, Pyr, 16.0f * S, TEXT("user"), ExoUI::ColTextDim, 1.6f * S);
	DlgTextMid(F, X0 + 38.0f * S, Pyr, 16.0f * S, ProfileName, ExoUI::ColTextDim, true, 0.0f, true);
	DlgText(F, X0, H - 46.0f * S, 15.0f * S, TEXT("v0.10.4"), ExoUI::ColTextFaint, false, 0.0f, true);

	// ---- network status pill (top-right)
	{
		FLinearColor DotCol;
		const FString Status = GetNetStatus(DotCol);
		const float Px = 20.0f * S;
		const float Tw = DlgTextW(Status, 16.0f * S, true);
		const float PillH = 38.0f * S;
		const float PillW = Px + 18.0f * S + 10.0f * S + Tw + 20.0f * S;
		const float PillX = W - 44.0f * S - PillW;
		const float PillY = 42.0f * S;
		DlgShadow(F, PillX, PillY, PillW, PillH, PillH * 0.5f, 8.0f * S, 0.30f);
		DlgRound(F, PillX, PillY, PillW, PillH, PillH * 0.5f, FLinearColor(0.045f, 0.05f, 0.064f, 0.80f), WhiteA(0.10f), 1.0f);
		DlgCircle(F, PillX + Px, PillY + PillH * 0.5f, 8.0f * S, MulA(DotCol, 0.25f));
		DlgCircle(F, PillX + Px, PillY + PillH * 0.5f, 4.5f * S, DotCol);
		DlgIcon(F, PillX + Px + 20.0f * S, PillY + PillH * 0.5f, 17.0f * S, TEXT("wifi"), ExoUI::ColTextDim, 1.7f * S);
		DlgTextMid(F, PillX + Px + 34.0f * S, PillY + PillH * 0.5f, 16.0f * S, Status, ExoUI::ColText, true, 0.0f, true);
	}

	// ---- main buttons
	struct FBtnDef { const TCHAR* Icon; FString Label; bool bPrimary; bool bEnabled; };
	const bool bHasSaves = U->HasAnySaves();
	const FBtnDef Btns[NumBtns] = {
		{ TEXT("play"), LocalizedKey(TEXT("Продолжить"), TEXT("Continue")), true, true },
		{ TEXT("save"), LocalizedKey(TEXT("Загрузить"), TEXT("Load Game")), false, true },
		{ TEXT("globe"), LocalizedKey(TEXT("Сетевая игра"), TEXT("Multiplayer")), false, true },
		{ TEXT("gear"), LocalizedKey(TEXT("Настройки"), TEXT("Settings")), false, true },
		{ TEXT("user"), LocalizedKey(TEXT("Персонаж"), TEXT("Character")), false, true },
		{ TEXT("exit"), LocalizedKey(TEXT("Выход"), TEXT("Exit")), false, true },
	};
	(void)bHasSaves;
	for (int32 i = 0; i < NumBtns; ++i)
	{
		const float Y = BtnsY + i * (BtnH + Gap);
		const bool bHover = IsHover(X0, Y, BtnW, BtnH);
		DrawMenuButton(F, X0, Y, BtnW, BtnH, Btns[i].Icon, Btns[i].Label, Btns[i].bPrimary, Btns[i].bEnabled, bHover, 19.0f * S);
		AddHit(X0, Y, BtnW, BtnH, EHit::RootBtn, i);
	}

	// Subtle hint at the bottom-right.
	DlgText(F, W - 44.0f * S, H - 46.0f * S, 14.0f * S, LocalizedKey(TEXT("ExoWorld · выживание на далёкой планете"), TEXT("ExoWorld · survival on a distant planet")), WhiteA(0.34f), false, 1.0f, true);
}

// ============================================================================ saves page

void SExoMainMenu::PaintSaves(const FCtx& C, float PX, float PY, float PW, float PH, float FY)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const float S = C.S;
	const TArray<FExoSaveInfo>& Saves = U->GetSaves();
	DrawPanelChrome(C, PX, PY, PW, PH, TEXT("save"), LocalizedKey(TEXT("Сохранения"), TEXT("Saves")));

	const int32 Fg = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, Fg };

	const float ContentX = PX + 26.0f * S;
	const float ContentY = PY + 100.0f * S;
	const float ContentB = FY - 14.0f * S;
	const float ListW = 604.0f * S;
	const float RowH = 88.0f * S;
	const float RowGap = 10.0f * S;
	// Stage 5.3: the first row («Новый мир») is taller — it embeds the «Сид мира» field and the «Случайный» button.
	const float RowH0 = 142.0f * S;
	const int32 VisibleRows = 6;
	const float ViewH = VisibleRows * RowH + (VisibleRows - 1) * RowGap;
	const int32 Total = 1 + Saves.Num();
	const float TotalH = RowH0 + static_cast<float>(Saves.Num()) * (RowH + RowGap);
	const float MaxScroll = FMath::Max(0.0f, TotalH - ViewH); // pixel scroll range
	SaveScroll = FMath::Clamp(SaveScroll, 0.0f, MaxScroll);
	SelectedSave = FMath::Clamp(SelectedSave, 0, FMath::Max(0, Total - 1));

	const float PrevX = ContentX + ListW + 28.0f * S;
	const float PrevW = PX + PW - 26.0f * S - PrevX;
	const float BigH = PrevW * 9.0f / 16.0f;

	// ---- entry list (pixel-scrolled, clipped to the list viewport)
	const int32 ListHitStart = Hits.Num();
	C.Out.PushClip(FSlateClippingZone(C.Geo.ToPaintGeometry(FVector2D(ListW + 1.0f * S, ViewH + 1.0f * S), FSlateLayoutTransform(FVector2D(ContentX, ContentY)))));
	{
		float RowY = ContentY - SaveScroll;
		for (int32 Idx = 0; Idx < Total; ++Idx)
		{
			const float ThisH = (Idx == 0) ? RowH0 : RowH;
			const float Y = RowY;
			RowY += ThisH + RowGap;
			if (Y + ThisH < ContentY - 1.0f || Y > ContentY + ViewH + 1.0f)
			{
				continue;
			}
			const bool bSel = Idx == SelectedSave;
			const bool bHover = IsHover(ContentX, Y, ListW, ThisH);

			if (bSel)
			{
				DlgShadow(C, ContentX, Y, ListW, ThisH, 12.0f * S, 10.0f * S, 0.40f);
				DlgRound(C, ContentX, Y, ListW, ThisH, 12.0f * S, FLinearColor(0.125f, 0.138f, 0.165f, 0.94f), ExoUI::ColAccent, 2.0f);
			}
			else
			{
				DlgRound(C, ContentX, Y, ListW, ThisH, 12.0f * S,
					bHover ? FLinearColor(0.10f, 0.11f, 0.135f, 0.86f) : FLinearColor(0.058f, 0.065f, 0.08f, 0.78f),
					bHover ? WhiteA(0.20f) : WhiteA(0.08f), 1.0f);
			}

			const float ThX = ContentX + 14.0f * S;
			const float ThY = Y + 12.0f * S;
			const float ThW = 92.0f * S;
			const float ThH = 64.0f * S;
			FString Name;
			FString Sub;
			FString SizeStr;
			if (Idx == 0)
			{
				DlgRound(F, ThX, ThY, ThW, ThH, 9.0f * S, FLinearColor(0.07f, 0.08f, 0.10f, 0.95f), WhiteA(bSel ? 0.30f : 0.10f), 1.0f);
				DlgCircle(F, ThX + ThW * 0.5f, ThY + ThH * 0.5f, 17.0f * S, MulA(ExoUI::ColAccent, 0.18f));
				DlgIcon(F, ThX + ThW * 0.5f, ThY + ThH * 0.5f, 22.0f * S, TEXT("plus"), ExoUI::ColAccent, 2.4f * S);
				Name = LocalizedKey(TEXT("Новый мир"), TEXT("New world"));
				Sub = LocalizedKey(TEXT("Создать новый мир · выберите сид ниже"), TEXT("Create a new world · pick a seed below"));
			}
			else
			{
				const FExoSaveInfo& Save = Saves[Idx - 1];
				DrawThumb(F, ThX, ThY, ThW, ThH, VariantForSlot(Save.Slot));
				DlgRound(F, ThX, ThY, ThW, ThH, 9.0f * S, FLinearColor::Transparent, bSel ? ExoUI::ColAccent : WhiteA(0.14f), bSel ? 1.5f : 1.0f);
				Name = Save.DisplayName;
				Sub = Save.Modified.GetTicks() > 0 ? Save.Modified.ToString(TEXT("%d.%m.%Y  %H:%M")) : FString(TEXT("—"));
				SizeStr = FormatBytes(Save.SizeBytes);
			}

			const float TextX = ContentX + 122.0f * S;
			const float TextMaxW = ListW - 122.0f * S - 110.0f * S;
			DlgTextMid(F, TextX, Y + 30.0f * S, 20.0f * S, ExoUI::Ellipsize(Name, 20.0f * S, true, TextMaxW), ExoUI::ColText, true);
			DlgTextMid(F, TextX, Y + 58.0f * S, 15.0f * S, ExoUI::Ellipsize(Sub, 15.0f * S, false, TextMaxW), ExoUI::ColTextDim);
			if (!SizeStr.IsEmpty())
			{
				DlgTextMid(F, ContentX + ListW - 16.0f * S, Y + 58.0f * S, 15.0f * S, SizeStr, ExoUI::ColTextDim, false, 1.0f);
			}
			// Row body is clickable as a whole; the seed field / «Случайный» button register their own hits below and win
			// because FindHit() scans the hit list backwards.
			AddHit(ContentX, Y, ListW, ThisH, EHit::SaveEntry, Idx);

			if (Idx == 0)
			{
				// ---- Stage 5.3: «Сид мира» editor inside the «Новый мир» card
				const float DivY = Y + 85.0f * S;
				DlgRect(F, ContentX + 14.0f * S, DivY, ListW - 28.0f * S, 1.0f * S, WhiteA(0.07f));
				const float CtrlH = 36.0f * S;
				const float SeedCy = Y + 111.0f * S;
				const float CtrlY = SeedCy - CtrlH * 0.5f;
				const float LabX = ContentX + 14.0f * S;
				const FString LabTxt = LocalizedKey(TEXT("Сид мира"), TEXT("World seed"));
				DlgTextMid(F, LabX, SeedCy, 15.0f * S, LabTxt, bSel ? ExoUI::ColText : ExoUI::ColTextDim, false);
				const float LabW = DlgTextW(LabTxt, 15.0f * S, false);
				const float FieldX = LabX + FMath::Max(LabW + 12.0f * S, 82.0f * S);
				const float FieldW = 214.0f * S;
				DrawField(F, FieldX, CtrlY, FieldW, CtrlH, EField::Seed, SeedText, TEXT("12346"), 17.0f * S);
				const float RandW = 146.0f * S;
				const float RandX = FieldX + FieldW + 10.0f * S;
				const FString RandTxt = LocalizedKey(TEXT("Случайный"), TEXT("Random"));
				DrawChipButton(F, RandX, CtrlY, RandW, CtrlH, RandTxt, false, IsHover(RandX, CtrlY, RandW, CtrlH), 15.0f * S);
				AddHit(RandX, CtrlY, RandW, CtrlH, EHit::SeedRandom, 0);
				DlgTextMid(F, ContentX + ListW - 14.0f * S, SeedCy, 12.0f * S, TEXT("0…4294967295"), ExoUI::ColTextFaint, false, 1.0f);
			}
		}
	}
	C.Out.PopClip();

	// Clamp every hit created by the list to the list viewport (scrolled rows can extend above/below it).
	for (int32 i = ListHitStart; i < Hits.Num(); ++i)
	{
		FHit& H = Hits[i];
		const float L = FMath::Max(H.Rect.Left, ContentX);
		const float T = FMath::Max(H.Rect.Top, ContentY);
		const float R = FMath::Min(H.Rect.Right, ContentX + ListW);
		const float B = FMath::Min(H.Rect.Bottom, ContentY + ViewH);
		if (R > L + 1.0f && B > T + 1.0f)
		{
			H.Rect = FSlateRect(L, T, R, B);
		}
		else
		{
			H.Type = EHit::None;
		}
	}

	// empty state hint
	if (Saves.Num() == 0)
	{
		const float EmptyY = ContentY + RowH0 + 42.0f * S;
		DlgIcon(F, ContentX + ListW * 0.5f, EmptyY, 34.0f * S, TEXT("save"), WhiteA(0.22f), 2.0f * S);
		DlgTextMid(F, ContentX + ListW * 0.5f, EmptyY + 44.0f * S, 19.0f * S, LocalizedKey(TEXT("Сохранений пока нет"), TEXT("No saves yet")), ExoUI::ColTextDim, true, 0.5f);
		DlgTextMid(F, ContentX + ListW * 0.5f, EmptyY + 72.0f * S, 16.0f * S, LocalizedKey(TEXT("Выберите сид и нажмите «Создать мир», чтобы начать приключение"), TEXT("Pick a seed and press \"Create world\" to start your adventure")), ExoUI::ColTextFaint, false, 0.5f);
	}

	// scrollbar when the list overflows
	if (MaxScroll > 0.5f)
	{
		const float BarX = ContentX + ListW + 8.0f * S;
		const float BarY = ContentY;
		const float BarH = ViewH;
		const float TrackW = 5.0f * S;
		DlgRound(C, BarX, BarY, TrackW, BarH, TrackW * 0.5f, WhiteA(0.06f));
		const float ThumbH = FMath::Clamp(BarH * ViewH / FMath::Max(TotalH, 1.0f), 40.0f * S, BarH);
		const float ThumbY = BarY + (BarH - ThumbH) * (MaxScroll > 0.0f ? SaveScroll / MaxScroll : 0.0f);
		DlgRound(C, BarX, ThumbY, TrackW, ThumbH, TrackW * 0.5f, MulA(ExoUI::ColAccent, 0.85f));
	}

	// ---- preview column
	{
		const FExoSaveInfo* SelSave = SelectedSave >= 1 ? &Saves[SelectedSave - 1] : nullptr;
		DlgShadow(C, PrevX, ContentY, PrevW, BigH, 14.0f * S, 18.0f * S, 0.45f);
		if (SelSave)
		{
			DrawThumb(F, PrevX, ContentY, PrevW, BigH, VariantForSlot(SelSave->Slot));
			DlgRound(F, PrevX, ContentY, PrevW, BigH, 14.0f * S, FLinearColor::Transparent, WhiteA(0.14f), 1.0f);
		}
		else
		{
			DrawThumb(F, PrevX, ContentY, PrevW, BigH, 0);
			DlgRound(F, PrevX, ContentY, PrevW, BigH, 14.0f * S, FLinearColor(0.02f, 0.025f, 0.035f, 0.45f), WhiteA(0.14f), 1.0f);
			DlgCircle(F, PrevX + PrevW * 0.5f, ContentY + BigH * 0.5f, 46.0f * S, FLinearColor(0.03f, 0.035f, 0.045f, 0.82f), ExoUI::ColAccent, 2.5f * S);
			DlgIcon(F, PrevX + PrevW * 0.5f, ContentY + BigH * 0.5f, 40.0f * S, TEXT("plus"), ExoUI::ColAccent, 3.2f * S);
		}

		float Y = ContentY + BigH + 26.0f * S;
		if (SelSave)
		{
			DlgText(F, PrevX, Y, 30.0f * S, ExoUI::Ellipsize(SelSave->DisplayName, 30.0f * S, true, PrevW - 240.0f * S), ExoUI::ColText, true, 0.0f, true);
			// chips: seed + format version
			const FString SeedChip = LocUInt(TEXT("Сид %u"), TEXT("Seed %u"), SelSave->Seed);
			const FString VerChip = SelSave->Version > 0 ? LocInt(TEXT("Формат v%d"), TEXT("Format v%d"), SelSave->Version) : FString(TEXT("—"));
			const float ChipH = 30.0f * S;
			const float ChipY = Y + 4.0f * S;
			const float W1 = DlgTextW(SeedChip, 15.0f * S, true) + 28.0f * S;
			const float W2 = DlgTextW(VerChip, 15.0f * S, true) + 28.0f * S;
			DlgRound(F, PrevX + PrevW - W1 - W2 - 8.0f * S, ChipY, W1, ChipH, ChipH * 0.5f, FLinearColor(0.07f, 0.08f, 0.10f, 0.85f), WhiteA(0.12f), 1.0f);
			DlgTextMid(F, PrevX + PrevW - W1 - W2 - 8.0f * S + W1 * 0.5f, ChipY + ChipH * 0.5f, 15.0f * S, SeedChip, ExoUI::ColText, true, 0.5f);
			DlgRound(F, PrevX + PrevW - W2, ChipY, W2, ChipH, ChipH * 0.5f, FLinearColor(0.07f, 0.08f, 0.10f, 0.85f), WhiteA(0.12f), 1.0f);
			DlgTextMid(F, PrevX + PrevW - W2 * 0.5f, ChipY + ChipH * 0.5f, 15.0f * S, VerChip, ExoUI::ColText, true, 0.5f);

			Y += 52.0f * S;
			const FString Line1 = LocStr(TEXT("Слот: %s"), TEXT("Slot: %s"), SelSave->Slot);
			const FString Line2 = LocStr(TEXT("Последнее изменение: %s"), TEXT("Last modified: %s"),
				SelSave->Modified.GetTicks() > 0 ? SelSave->Modified.ToString(TEXT("%d.%m.%Y в %H:%M")) : FString(TEXT("—")));
			const FString Line3 = LocStr(TEXT("Размер на диске: %s"), TEXT("Size on disk: %s"), FormatBytes(SelSave->SizeBytes));
			DlgText(F, PrevX, Y, 18.0f * S, Line1, ExoUI::ColTextDim);
			Y += 30.0f * S;
			DlgText(F, PrevX, Y, 18.0f * S, Line2, ExoUI::ColTextDim);
			Y += 30.0f * S;
			DlgText(F, PrevX, Y, 18.0f * S, Line3, ExoUI::ColTextDim);
			Y += 38.0f * S;
			DlgText(F, PrevX, Y, 16.0f * S, LocalizedKey(TEXT("Дважды щёлкните по сохранению, чтобы загрузить его."), TEXT("Double-click a save to load it.")), ExoUI::ColTextFaint);
		}
		else
		{
			DlgText(F, PrevX, Y, 28.0f * S, LocalizedKey(TEXT("Новый мир"), TEXT("New world")), ExoUI::ColText, true, 0.0f, true);
			Y += 40.0f * S;
			// Stage 5.3: effective world seed (clamped uint32 from the «Сид мира» field on the left).
			const uint32 SeedVal = GetSeedFromText();
			const FString SeedChip = LocUInt(TEXT("Сид мира: %u"), TEXT("World seed: %u"), SeedVal);
			const float SeedChipH = 32.0f * S;
			const float SeedChipW = DlgTextW(SeedChip, 17.0f * S, true) + 34.0f * S;
			DlgRound(F, PrevX, Y, SeedChipW, SeedChipH, SeedChipH * 0.5f, FLinearColor(1.0f, 0.43f, 0.06f, 0.16f), ExoUI::ColAccent, 1.2f * S);
			DlgTextMid(F, PrevX + SeedChipW * 0.5f, Y + SeedChipH * 0.5f, 17.0f * S, SeedChip, ExoUI::ColAccentHi, true, 0.5f);
			Y += 40.0f * S;
			DlgText(F, PrevX, Y, 17.0f * S, LocalizedKey(TEXT("Чистый мир, сгенерированный с нуля процедурной планетой."), TEXT("A fresh world generated from scratch on a procedural planet.")), ExoUI::ColTextDim);
			Y += 23.0f * S;
			DlgText(F, PrevX, Y, 17.0f * S, LocalizedKey(TEXT("Горы, реки и озёра, руды, леса и заброшенные постройки."), TEXT("Mountains, rivers and lakes, ores, forests and abandoned structures.")), ExoUI::ColTextDim);
			Y += 23.0f * S;
			const FString SlotPreview = FString::Printf(TEXT("World_%s"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
			DlgText(F, PrevX, Y, 15.0f * S, LocStr(TEXT("Слот будет создан автоматически: %s"), TEXT("The slot will be created automatically: %s"), SlotPreview), ExoUI::ColTextFaint);
			Y += 21.0f * S;
			DlgText(F, PrevX, Y, 15.0f * S, LocalizedKey(TEXT("Одинаковый сид — одинаковый мир. Измените сид слева и нажмите «Создать мир» или Enter."), TEXT("Same seed, same world. Edit the seed on the left, then press \"Create world\" or Enter.")), ExoUI::ColTextFaint);
		}
	}

	// ---- footer
	const float BtnH = 48.0f * S;
	const float FootY = FY + 22.0f * S;
	{
		const bool bHover = IsHover(PX + 26.0f * S, FootY, 176.0f * S, BtnH);
		DrawFooterButton(F, PX + 26.0f * S, FootY, 176.0f * S, BtnH, TEXT("back"), LocalizedKey(TEXT("Назад"), TEXT("Back")), false, true, bHover, 18.0f * S);
		AddHit(PX + 26.0f * S, FootY, 176.0f * S, BtnH, EHit::BackBtn, 0);
	}
	{
		const float PrimW = 238.0f * S;
		const float PrimX = PX + PW - 26.0f * S - PrimW;
		const float DelX = PrimX - 14.0f * S - 192.0f * S;
		const bool bHoverDel = IsHover(DelX, FootY, 192.0f * S, BtnH);
		const bool bDelEnabled = SelectedSave >= 1;
		// Delete: danger-tinted ghost
		{
			const FLinearColor Border = bHoverDel && bDelEnabled ? MulA(ExoUI::ColRed, 0.65f) : WhiteA(0.09f);
			const FLinearColor Fill = bDelEnabled ? FLinearColor(0.10f, 0.06f, 0.06f, bHoverDel ? 0.85f : 0.55f) : FLinearColor(0.06f, 0.06f, 0.07f, 0.45f);
			DlgRound(F, DelX, FootY, 192.0f * S, BtnH, 10.0f * S, Fill, Border, 1.0f);
			const FLinearColor Col = bDelEnabled ? (bHoverDel ? ExoUI::ColRed : ExoUI::ColText) : WhiteA(0.30f);
			DlgIcon(F, DelX + 28.0f * S, FootY + BtnH * 0.5f, 19.0f * S, TEXT("trash"), bDelEnabled ? (bHoverDel ? ExoUI::ColRed : ExoUI::ColTextDim) : WhiteA(0.28f), 1.9f * S);
			DlgTextMid(F, DelX + 54.0f * S, FootY + BtnH * 0.5f, 18.0f * S, LocalizedKey(TEXT("Удалить"), TEXT("Delete")), Col, true);
			AddHit(DelX, FootY, 192.0f * S, BtnH, EHit::SaveDelete, 0);
		}
		// Primary: Load / Create
		const bool bHoverPrim = IsHover(PrimX, FootY, PrimW, BtnH);
		const bool bNew = SelectedSave == 0;
		DrawFooterButton(F, PrimX, FootY, PrimW, BtnH, bNew ? TEXT("plus") : TEXT("play"),
			bNew ? LocalizedKey(TEXT("Создать мир"), TEXT("Create world")) : LocalizedKey(TEXT("Загрузить"), TEXT("Load")),
			true, true, bHoverPrim, 18.0f * S);
		AddHit(PrimX, FootY, PrimW, BtnH, EHit::SavePrimary, 0);
	}

	DrawNotice(C, PX + PW * 0.5f, FY - 6.0f * S);
}

// ============================================================================ settings page

void SExoMainMenu::PaintSettings(const FCtx& C, float PX, float PY, float PW, float PH, float FY)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const float S = C.S;
	DrawPanelChrome(C, PX, PY, PW, PH, TEXT("gear"), LocalizedKey(TEXT("Настройки"), TEXT("Settings")));

	const int32 Fg = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, Fg };

	// QA: force a category for screenshots (Exo.UI.QASettingsCat 0..4).
	int32 Cat = Draft.Category;
	if (const IConsoleVariable* CV = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.UI.QASettingsCat")))
	{
		const int32 QA = CV->GetInt();
		if (QA >= 0 && QA <= 4)
		{
			Cat = QA;
		}
	}

	// ---- sidebar
	const float SideW = 262.0f * S;
	const TCHAR* CatIcons[5] = { TEXT("gear"), TEXT("signal"), TEXT("grid"), TEXT("globe"), TEXT("chat") };
	const FString CatNames[5] = {
		LocalizedKey(TEXT("Графика"), TEXT("Graphics")),
		LocalizedKey(TEXT("Звук"), TEXT("Sound")),
		LocalizedKey(TEXT("Управление"), TEXT("Controls")),
		LocalizedKey(TEXT("Сеть"), TEXT("Network")),
		LocalizedKey(TEXT("Интерфейс"), TEXT("Interface")),
	};
	const float ItemX = PX + 14.0f * S;
	const float ItemW = SideW - 28.0f * S;
	const float ItemH = 50.0f * S;
	const float ItemGap = 8.0f * S;
	const float ItemY0 = PY + 102.0f * S;
	DlgRect(F, PX + SideW, PY + 84.0f * S, 1.0f, PH - 84.0f * S - 92.0f * S, WhiteA(0.07f));
	for (int32 i = 0; i < 5; ++i)
	{
		const float Y = ItemY0 + i * (ItemH + ItemGap);
		if (i == 1 || i == 4)
		{
			DlgRect(F, PX + 26.0f * S, Y - ItemGap * 0.5f, SideW - 52.0f * S, 1.0f, WhiteA(0.07f));
		}
		const bool bActive = Cat == i;
		const bool bHover = IsHover(ItemX, Y, ItemW, ItemH);
		if (bActive)
		{
			// Gradient fill below the panel content layer so the icon + label (drawn at F) stay on top.
			DlgShadow(C, ItemX, Y, ItemW, ItemH, 10.0f * S, 8.0f * S, 0.35f);
			DlgGrad(C, ItemX, Y, ItemW, ItemH, FLinearColor(1.0f, 0.53f, 0.15f, 1.0f), FLinearColor(0.90f, 0.38f, 0.03f, 1.0f), true, 10.0f * S);
			DlgRound(C, ItemX, Y, ItemW, ItemH, 10.0f * S, FLinearColor::Transparent, WhiteA(0.20f), 1.0f);
			DlgIcon(F, ItemX + 32.0f * S, Y + ItemH * 0.5f, 21.0f * S, CatIcons[i], FLinearColor::White, 2.0f * S);
			DlgTextMid(F, ItemX + 60.0f * S, Y + ItemH * 0.5f, 19.0f * S, CatNames[i], FLinearColor::White, true);
		}
		else
		{
			if (bHover)
			{
				DlgRound(F, ItemX, Y, ItemW, ItemH, 10.0f * S, WhiteA(0.07f));
			}
			DlgIcon(F, ItemX + 32.0f * S, Y + ItemH * 0.5f, 21.0f * S, CatIcons[i], bHover ? ExoUI::ColText : ExoUI::ColTextDim, 1.9f * S);
			DlgTextMid(F, ItemX + 60.0f * S, Y + ItemH * 0.5f, 19.0f * S, CatNames[i], bHover ? ExoUI::ColText : ExoUI::ColTextDim, bHover);
		}
		AddHit(ItemX, Y, ItemW, ItemH, EHit::SettingsCat, i);
	}

	// ---- QA hooks: simulated slider drag + Apply / Reset button presses (once per changed cvar value).
	// Examples: Exo.UI.QASliderDrag "3:0.64" → Mouse sensitivity slider dragged to 64% of its track;
	//           Exo.UI.QASettingsAction "apply" / "reset" → same handlers as the footer buttons.
	{
		if (!GExoUIQASliderDrag.IsEmpty())
		{
			const FString Drag = GExoUIQASliderDrag;
			GExoUIQASliderDrag.Empty(); // consume once so the same command can be repeated
			FString IdStr, PosStr;
			if (Drag.Split(TEXT(":"), &IdStr, &PosStr))
			{
				ApplySliderValue(FCString::Atoi(*IdStr), FCString::Atof(*PosStr));
				UE_LOG(LogExoWorld, Log, TEXT("ExoMenu QA: slider %s dragged to t=%s (MouseSensitivity draft=%.2f)."), *IdStr, *PosStr, Draft.MouseSensitivity);
			}
		}
		if (!GExoUIQASettingsAction.IsEmpty())
		{
			FString Act = GExoUIQASettingsAction.ToLower();
			GExoUIQASettingsAction.Empty(); // consume once so the same command can be repeated
			FHit Fake;
			if (Act == TEXT("apply"))
			{
				Fake.Type = EHit::SettingsApply;
			}
			else if (Act == TEXT("reset"))
			{
				Fake.Type = EHit::SettingsReset;
			}
			else if (Act == TEXT("minimum") || Act == TEXT("min"))
			{
				// Stage 5.6 QA: same handler as the «Минимум (слабый ПК)» preset chip.
				Fake.Type = EHit::PresetMin;
			}
			if (Fake.Type != EHit::None)
			{
				HandleClick(Fake);
				UE_LOG(LogExoWorld, Log, TEXT("ExoMenu QA: settings action '%s' handled (MouseSensitivity draft=%.2f, stored=%.2f)."),
					*Act, Draft.MouseSensitivity, U->GetSettingFloat(TEXT("MouseSensitivity"), 1.0f));
			}
		}
	}

	// ---- content area
	const float ConX0 = PX + SideW + 30.0f * S;
	const float ConX1 = PX + PW - 36.0f * S;
	const float ConW = ConX1 - ConX0;
	const float Top = PY + 104.0f * S;

	if (Cat == 0)
	{
		// ==================================================================== Graphics (Stage 5.6)
		// Preset chips (Low / Medium / High / Ultra + one-click «Минимум (слабый ПК)») stay pinned at the top; the
		// 20+ individual controls below are a clipped, wheel-scrollable list (PushClip + slim scrollbar, same pattern
		// as the Saves list). Every control has a full "off / minimum" choice.
		const float ChipY = Top - 2.0f * S;
		const float ChipH = 38.0f * S;
		const FString PresetNames[4] = {
			LocalizedKey(TEXT("Низкий"), TEXT("Low")), LocalizedKey(TEXT("Средний"), TEXT("Medium")),
			LocalizedKey(TEXT("Высокий"), TEXT("High")), LocalizedKey(TEXT("Ультра"), TEXT("Ultra")),
		};
		const float MinW = 218.0f * S;
		const float ChipGap = 10.0f * S;
		const float ChipW = FMath::Max(70.0f * S, (ConW - MinW - 4.0f * ChipGap) / 4.0f);
		for (int32 i = 0; i < 4; ++i)
		{
			const float X = ConX0 + i * (ChipW + ChipGap);
			DrawChipButton(F, X, ChipY, ChipW, ChipH, PresetNames[i], Draft.Quality == i && !Draft.bMinimumPreset, IsHover(X, ChipY, ChipW, ChipH), 17.0f * S);
			AddHit(X, ChipY, ChipW, ChipH, EHit::QualityChip, i);
		}
		{
			const float X = ConX0 + ConW - MinW;
			DrawChipButton(F, X, ChipY, MinW, ChipH, LocalizedKey(TEXT("Минимум (слабый ПК)"), TEXT("Minimum (weak PC)")), Draft.bMinimumPreset, IsHover(X, ChipY, MinW, ChipH), 17.0f * S);
			AddHit(X, ChipY, MinW, ChipH, EHit::PresetMin, 0);
		}
		DlgText(F, ConX0, ChipY + ChipH + 5.0f * S, 13.5f * S, LocalizedKey(
			TEXT("«Минимум» — для слабого ПК: тени, Lumen, эффекты, туман, звёзды, вода-дымка, трава, анимации и дальний план выключены, 50% разрешения, 20% дальности, 60 FPS. Остальные строки можно менять по одной; всё применяется кнопкой «Применить»."),
			TEXT("\"Minimum\" is for weak PCs: shadows, Lumen, effects, fog, stars, water mist, grass, animations and far terrain off, 50% resolution, 20% view distance, 60 FPS. Tune any row individually; everything is applied with Apply.")),
			ExoUI::ColTextFaint);
		const float DivY = ChipY + ChipH + 27.0f * S;
		DlgRect(F, ConX0, DivY, ConW, 1.0f, WhiteA(0.07f));

		// ---- scrollable list layout
		enum ERow : int32
		{
			R_Res = 0, R_Window, R_VSync, R_MaxFPS, R_FOV, R_ScreenPct,
			R_Shadow, R_AA, R_Lumen, R_Reflections,
			R_Bloom, R_MotionBlur, R_LensFlare, R_Clouds, R_MountainFog, R_SkyBodies, R_WaterQ, R_WaterMist,
			R_ViewDist, R_FarTerrain, R_FarDist, R_Grass, R_Animations
		};
		struct FItem { int32 bSection; int32 Id; };
		static const FItem Items[] = {
			{ 1, 0 }, { 0, R_Res }, { 0, R_Window }, { 0, R_VSync }, { 0, R_MaxFPS }, { 0, R_FOV }, { 0, R_ScreenPct },
			{ 1, 1 }, { 0, R_Shadow }, { 0, R_AA }, { 0, R_Lumen }, { 0, R_Reflections },
			{ 1, 2 }, { 0, R_Bloom }, { 0, R_MotionBlur }, { 0, R_LensFlare }, { 0, R_Clouds }, { 0, R_MountainFog }, { 0, R_SkyBodies }, { 0, R_WaterQ }, { 0, R_WaterMist },
			{ 1, 3 }, { 0, R_ViewDist }, { 0, R_FarTerrain }, { 0, R_FarDist }, { 0, R_Grass }, { 0, R_Animations },
		};
		const FString SectionTitles[4] = {
			LocalizedKey(TEXT("Экран и производительность"), TEXT("Display & performance")),
			LocalizedKey(TEXT("Тени и освещение"), TEXT("Shadows & lighting")),
			LocalizedKey(TEXT("Эффекты, небо и вода"), TEXT("Effects, sky & water")),
			LocalizedKey(TEXT("Дальность, мир и анимации"), TEXT("Distance, world & animations")),
		};
		const float ViewTop = DivY + 8.0f * S;
		const float ViewBottom = FY - 6.0f * S;
		const float ViewH = FMath::Max(40.0f * S, ViewBottom - ViewTop);
		const float RowH = 50.0f * S;
		const float SecH = 34.0f * S;
		float TotalH = 0.0f;
		for (const FItem& It : Items)
		{
			TotalH += It.bSection ? SecH : RowH;
		}
		const float MaxScroll = FMath::Max(0.0f, TotalH - ViewH);
		SettingsScrollMax = MaxScroll;
		SettingsScroll = FMath::Clamp(SettingsScroll, 0.0f, MaxScroll);

		const float CtrlW = 340.0f * S;
		const float CtrlX = ConX1 - CtrlW - 14.0f * S;
		const float SliderW = 250.0f * S;
		const FString OnTxt = LocalizedKey(TEXT("Вкл"), TEXT("On"));
		const FString OffTxt = LocalizedKey(TEXT("Выкл"), TEXT("Off"));

		const int32 ListHitStart = Hits.Num();
		C.Out.PushClip(FSlateClippingZone(C.Geo.ToPaintGeometry(FVector2D(ConW + 18.0f * S, ViewH + 1.0f * S), FSlateLayoutTransform(FVector2D(ConX0, ViewTop)))));
		float RowY = ViewTop - SettingsScroll;
		for (const FItem& It : Items)
		{
			const float ThisH = It.bSection ? SecH : RowH;
			const float Y = RowY;
			RowY += ThisH;
			if (Y + ThisH < ViewTop - 1.0f || Y > ViewTop + ViewH + 1.0f)
			{
				continue;
			}
			const float Cy = Y + ThisH * 0.5f;
			if (It.bSection)
			{
				DlgIcon(F, ConX0 + 9.0f * S, Cy + 2.0f * S, 14.0f * S, TEXT("chevron_right"), ExoUI::ColAccent, 2.2f * S);
				DlgTextMid(F, ConX0 + 28.0f * S, Cy + 2.0f * S, 15.0f * S, SectionTitles[FMath::Clamp(It.Id, 0, 3)], ExoUI::ColAccent, true);
				DlgRect(F, ConX0 + 28.0f * S, Y + ThisH - 5.0f * S, ConW - 20.0f * S, 1.0f, WhiteA(0.06f));
				continue;
			}
			auto Label = [&](const FString& Txt)
			{
				DlgTextMid(F, ConX0, Cy, 18.0f * S, Txt, ExoUI::ColText);
			};
			const float CycY = Cy - 19.0f * S;
			const float CycH = 38.0f * S;
			switch (It.Id)
			{
			case R_Res:
			{
				Label(LocalizedKey(TEXT("Разрешение"), TEXT("Resolution")));
				const FIntPoint Res = ResList.IsValidIndex(Draft.ResIdx) ? ResList[Draft.ResIdx] : FIntPoint(1920, 1080);
				DrawCycler(F, CtrlX, CycY, CtrlW, CycH, 0, FString::Printf(TEXT("%d×%d"), Res.X, Res.Y), 17.0f * S);
				break;
			}
			case R_Window:
			{
				Label(LocalizedKey(TEXT("Режим экрана"), TEXT("Window mode")));
				const FString Modes[3] = {
					LocalizedKey(TEXT("Оконный"), TEXT("Windowed")),
					LocalizedKey(TEXT("Без рамок (полный экран)"), TEXT("Borderless fullscreen")),
					LocalizedKey(TEXT("Эксклюзивный полный экран"), TEXT("Exclusive fullscreen")) };
				DrawCycler(F, CtrlX, CycY, CtrlW, CycH, 1, Modes[FMath::Clamp(Draft.WindowMode, 0, 2)], 16.0f * S);
				break;
			}
			case R_VSync:
				Label(LocalizedKey(TEXT("Вертикальная синхронизация (VSync)"), TEXT("Vertical sync (VSync)")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.VSync != 0, Draft.VSync ? OnTxt : OffTxt, TgVSync);
				break;
			case R_MaxFPS:
			{
				Label(LocalizedKey(TEXT("Ограничение FPS"), TEXT("FPS limit")));
				const int32 Cap = FMath::Clamp(Draft.MaxFPS, 0, 1000);
				const FString CapTxt = Cap <= 0 ? LocalizedKey(TEXT("Выкл. (без ограничения)"), TEXT("Off (unlimited)")) : FString::Printf(TEXT("%d FPS"), Cap);
				DrawCycler(F, CtrlX, CycY, CtrlW, CycH, 3, CapTxt, 17.0f * S);
				break;
			}
			case R_FOV:
			{
				const float T = FMath::Clamp((Draft.FOV - 80.0f) / 30.0f, 0.0f, 1.0f);
				DrawSliderRow(F, ConX0, CtrlX, SliderW, CtrlX + CtrlW, Cy, ESlider::FOV, LocalizedKey(TEXT("Угол обзора (FOV)"), TEXT("Field of view (FOV)")), T, FString::Printf(TEXT("%d°"), FMath::RoundToInt(Draft.FOV)));
				break;
			}
			case R_ScreenPct:
			{
				const float T = FMath::Clamp((static_cast<float>(Draft.ScreenPercentage) - 50.0f) / 50.0f, 0.0f, 1.0f);
				DrawSliderRow(F, ConX0, CtrlX, SliderW, CtrlX + CtrlW, Cy, ESlider::ScreenPercentage, LocalizedKey(TEXT("Масштаб разрешения"), TEXT("Resolution scale")), T, FString::Printf(TEXT("%d%%"), FMath::Clamp(Draft.ScreenPercentage, 50, 100)));
				break;
			}
			case R_Shadow:
			{
				Label(LocalizedKey(TEXT("Тени"), TEXT("Shadows")));
				const FString Q[4] = { OffTxt, LocalizedKey(TEXT("Низкое"), TEXT("Low")), LocalizedKey(TEXT("Среднее"), TEXT("Medium")), LocalizedKey(TEXT("Высокое"), TEXT("High")) };
				DrawCycler(F, CtrlX, CycY, CtrlW, CycH, 2, Q[FMath::Clamp(Draft.Shadow, 0, 3)], 17.0f * S);
				break;
			}
			case R_AA:
			{
				Label(LocalizedKey(TEXT("Сглаживание"), TEXT("Anti-aliasing")));
				const FString Q[4] = { OffTxt, FString(TEXT("FXAA")), FString(TEXT("TAA")), FString(TEXT("TSR")) };
				DrawCycler(F, CtrlX, CycY, CtrlW, CycH, 4, Q[FMath::Clamp(Draft.AA, 0, 3)], 17.0f * S);
				break;
			}
			case R_Lumen:
				Label(LocalizedKey(TEXT("Глобальное освещение (Lumen)"), TEXT("Global illumination (Lumen)")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.LumenGI != 0, Draft.LumenGI ? OnTxt : OffTxt, TgLumenGI);
				break;
			case R_Reflections:
				Label(LocalizedKey(TEXT("Отражения (Lumen)"), TEXT("Reflections (Lumen)")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.Reflections != 0, Draft.Reflections ? OnTxt : OffTxt, TgReflections);
				break;
			case R_Bloom:
				Label(LocalizedKey(TEXT("Свечение (Bloom)"), TEXT("Bloom")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.Bloom != 0, Draft.Bloom ? OnTxt : OffTxt, TgBloom);
				break;
			case R_MotionBlur:
				Label(LocalizedKey(TEXT("Размытие в движении"), TEXT("Motion blur")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.MotionBlur != 0, Draft.MotionBlur ? OnTxt : OffTxt, TgMotionBlur);
				break;
			case R_LensFlare:
				Label(LocalizedKey(TEXT("Блики объектива"), TEXT("Lens flare")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.LensFlare != 0, Draft.LensFlare ? OnTxt : OffTxt, TgLensFlare);
				break;
			case R_Clouds:
			{
				Label(LocalizedKey(TEXT("Облака"), TEXT("Clouds")));
				const FString Q[3] = { OffTxt, LocalizedKey(TEXT("Облегчённые"), TEXT("Lite")), LocalizedKey(TEXT("Полные"), TEXT("Full")) };
				DrawCycler(F, CtrlX, CycY, CtrlW, CycH, 5, Q[FMath::Clamp(Draft.Clouds, 0, 2)], 17.0f * S);
				break;
			}
			case R_MountainFog:
				Label(LocalizedKey(TEXT("Туман в горах"), TEXT("Mountain fog")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.MountainFog != 0, Draft.MountainFog ? OnTxt : OffTxt, TgMountainFog);
				break;
			case R_SkyBodies:
				Label(LocalizedKey(TEXT("Звёзды и луна"), TEXT("Stars & moon")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.SkyBodies != 0, Draft.SkyBodies ? OnTxt : OffTxt, TgSkyBodies);
				break;
			case R_WaterQ:
			{
				Label(LocalizedKey(TEXT("Качество воды"), TEXT("Water quality")));
				const FString Q[4] = { LocalizedKey(TEXT("Низкое"), TEXT("Low")), LocalizedKey(TEXT("Среднее"), TEXT("Medium")), LocalizedKey(TEXT("Высокое"), TEXT("High")), LocalizedKey(TEXT("Ультра"), TEXT("Ultra")) };
				DrawCycler(F, CtrlX, CycY, CtrlW, CycH, 6, Q[FMath::Clamp(Draft.WaterQuality, 0, 3)], 17.0f * S);
				break;
			}
			case R_WaterMist:
				Label(LocalizedKey(TEXT("Дымка над водой"), TEXT("Water mist")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.WaterMist != 0, Draft.WaterMist ? OnTxt : OffTxt, TgWaterMist);
				break;
			case R_ViewDist:
			{
				const float T = FMath::Clamp((Draft.ViewDistance - 0.2f) / 1.3f, 0.0f, 1.0f);
				DrawSliderRow(F, ConX0, CtrlX, SliderW, CtrlX + CtrlW, Cy, ESlider::ViewDistance, LocalizedKey(TEXT("Дальность прорисовки"), TEXT("View distance")), T, FString::Printf(TEXT("%d%%"), FMath::RoundToInt(FMath::Clamp(Draft.ViewDistance, 0.2f, 1.5f) * 100.0f)));
				break;
			}
			case R_FarTerrain:
				Label(LocalizedKey(TEXT("Дальний план"), TEXT("Far terrain")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.FarTerrain != 0, Draft.FarTerrain ? OnTxt : OffTxt, TgFarTerrain);
				break;
			case R_FarDist:
			{
				const float Dist = FMath::Clamp(Draft.FarTerrainDistance, 400.0f, 4000.0f);
				const float T = (Dist - 400.0f) / 3600.0f;
				DrawSliderRow(F, ConX0, CtrlX, SliderW, CtrlX + CtrlW, Cy, ESlider::FarTerrainDistance, LocalizedKey(TEXT("Дистанция дальнего плана"), TEXT("Far terrain distance")), T, LocInt(TEXT("%d м"), TEXT("%d m"), FMath::RoundToInt(Dist)));
				break;
			}
			case R_Grass:
			{
				const float G = FMath::Clamp(Draft.GrassDensity, 0.0f, 1.0f);
				const FString ValTxt = G <= 0.005f ? OffTxt : FString::Printf(TEXT("%d%%"), FMath::RoundToInt(G * 100.0f));
				DrawSliderRow(F, ConX0, CtrlX, SliderW, CtrlX + CtrlW, Cy, ESlider::GrassDensity, LocalizedKey(TEXT("Трава и кусты"), TEXT("Grass & shrubs")), G, ValTxt);
				break;
			}
			case R_Animations:
				Label(LocalizedKey(TEXT("Анимации (ветер, появление)"), TEXT("Animations (wind, spawn-in)")));
				DrawToggle(F, CtrlX + CtrlW, Cy, Draft.Animations != 0, Draft.Animations ? OnTxt : OffTxt, TgAnimations);
				break;
			default:
				break;
			}
		}
		C.Out.PopClip();

		// Clamp every hit created by the list to the visible viewport (scrolled rows extend above/below it).
		for (int32 i = ListHitStart; i < Hits.Num(); ++i)
		{
			FHit& H = Hits[i];
			const float L = FMath::Max(H.Rect.Left, ConX0);
			const float T2 = FMath::Max(H.Rect.Top, ViewTop);
			const float R = FMath::Min(H.Rect.Right, ConX1 + 14.0f * S);
			const float B = FMath::Min(H.Rect.Bottom, ViewTop + ViewH);
			if (R > L + 1.0f && B > T2 + 1.0f)
			{
				H.Rect = FSlateRect(L, T2, R, B);
			}
			else
			{
				H.Type = EHit::None;
			}
		}

		// Slim scrollbar on the right edge of the list (same style as the Saves list).
		if (MaxScroll > 0.5f)
		{
			const float BarX = ConX1 + 2.0f * S;
			const float TrackW = 5.0f * S;
			DlgRound(C, BarX, ViewTop, TrackW, ViewH, TrackW * 0.5f, WhiteA(0.06f));
			const float ThumbH = FMath::Clamp(ViewH * ViewH / FMath::Max(TotalH, 1.0f), 36.0f * S, ViewH);
			const float ThumbY = ViewTop + (ViewH - ThumbH) * (MaxScroll > 0.0f ? SettingsScroll / MaxScroll : 0.0f);
			DlgRound(C, BarX, ThumbY, TrackW, ThumbH, TrackW * 0.5f, MulA(ExoUI::ColAccent, 0.85f));
		}
	}
	else if (Cat == 1)
	{
		// Sound
		const float Cy = Top + 28.0f * S;
		const float TrackX = ConX0 + 250.0f * S;
		const float TrackW = ConW - 250.0f * S - 92.0f * S;
		DrawSliderRow(F, ConX0, TrackX, TrackW, ConX1, Cy, ESlider::Volume, LocalizedKey(TEXT("Общая громкость"), TEXT("Master volume")), Draft.Volume / 100.0f, FString::Printf(TEXT("%d%%"), FMath::RoundToInt(Draft.Volume)));
		DlgRect(F, ConX0, Cy + 40.0f * S, ConW, 1.0f, WhiteA(0.07f));

		DlgIcon(F, ConX0 + 14.0f * S, Cy + 86.0f * S, 22.0f * S, TEXT("signal"), ExoUI::ColTextDim, 1.8f * S);
		DlgTextMid(F, ConX0 + 40.0f * S, Cy + 86.0f * S, 18.0f * S, LocalizedKey(TEXT("Громкость применяется ко всем звукам игры и сохраняется между запусками."), TEXT("Volume applies to all game audio and is saved between sessions.")), ExoUI::ColTextDim);
		DlgTextMid(F, ConX0 + 40.0f * S, Cy + 120.0f * S, 18.0f * S, LocalizedKey(TEXT("0% — полная тишина, 100% — исходная громкость."), TEXT("0% is muted, 100% is the original loudness.")), ExoUI::ColTextFaint);
	}
	else if (Cat == 2)
	{
		// Controls: mouse sensitivity slider (Stage 5.1) + read-only key list (two columns)
		{
			const float SliderCy = Top + 20.0f * S;
			const float TrackX = ConX0 + 250.0f * S;
			const float TrackW = ConW - 250.0f * S - 92.0f * S;
			const float Sens = FMath::Clamp(Draft.MouseSensitivity, 0.2f, 3.0f);
			const float T = FMath::Clamp((Sens - 0.2f) / 2.8f, 0.0f, 1.0f);
			DrawSliderRow(F, ConX0, TrackX, TrackW, ConX1, SliderCy, ESlider::MouseSensitivity,
				LocalizedKey(TEXT("Чувствительность мыши"), TEXT("Mouse sensitivity")), T, FString::Printf(TEXT("%.2f×"), Sens));
			DlgText(F, ConX0, SliderCy + 26.0f * S, 15.0f * S,
				LocalizedKey(TEXT("Скорость обзора мышью: 0.20× — медленно, 1.00× — стандарт, 3.00× — быстро. Применяется кнопкой «Применить»."),
					TEXT("Mouse look speed: 0.20× slow, 1.00× default, 3.00× fast. Applied with the Apply button.")), ExoUI::ColTextFaint);
			DlgRect(F, ConX0, SliderCy + 54.0f * S, ConW, 1.0f, WhiteA(0.07f));
		}
		const float ListTop = Top + 76.0f * S;
		struct FKeyRow { const TCHAR* Key; const TCHAR* Ru; const TCHAR* En; };
		static const FKeyRow Rows[] = {
			{ TEXT("W A S D"), TEXT("Перемещение"), TEXT("Move") },
			{ TEXT("Space"), TEXT("Прыжок"), TEXT("Jump") },
			{ TEXT("Shift"), TEXT("Бег"), TEXT("Sprint") },
			{ TEXT("Ctrl / C"), TEXT("Присесть"), TEXT("Crouch") },
			{ TEXT("ЛКМ"), TEXT("Добыча и рубка"), TEXT("Mine / chop") },
			{ TEXT("Колесо мыши"), TEXT("Выбор слота"), TEXT("Select hotbar slot") },
			{ TEXT("Q"), TEXT("Сменить инструмент"), TEXT("Cycle tool") },
			{ TEXT("F"), TEXT("Взаимодействие / питьё"), TEXT("Interact / drink") },
			{ TEXT("L"), TEXT("Налобный фонарь"), TEXT("Headlamp") },
			{ TEXT("1 – 8"), TEXT("Слоты быстрого доступа"), TEXT("Hotbar slots") },
			{ TEXT("Tab"), TEXT("Канал чата (в чате)"), TEXT("Chat channel (in chat)") },
			{ TEXT("I"), TEXT("Инвентарь и крафт"), TEXT("Inventory & crafting") },
			{ TEXT("B"), TEXT("Меню строительства"), TEXT("Build menu") },
			{ TEXT("R"), TEXT("Повернуть блок"), TEXT("Rotate block") },
			{ TEXT("G"), TEXT("Сетка 1 м / 25 см"), TEXT("Grid 1 m / 25 cm") },
			{ TEXT("V"), TEXT("Горизонтальная привязка"), TEXT("Horizontal snap") },
			{ TEXT("Enter"), TEXT("Открыть чат"), TEXT("Open chat") },
			{ TEXT("Esc"), TEXT("Пауза / назад"), TEXT("Pause / back") },
			{ TEXT("F1"), TEXT("Скрыть HUD"), TEXT("Hide HUD") },
			{ TEXT("F3"), TEXT("Отладочная панель"), TEXT("Debug overlay") },
			{ TEXT("F4"), TEXT("Режим отладки"), TEXT("Debug view") },
			{ TEXT("F5 / F12"), TEXT("Сохранение / скриншот"), TEXT("Save / screenshot") },
		};
		const int32 NumRows = UE_ARRAY_COUNT(Rows);
		const int32 RowsPerCol = (NumRows + 1) / 2;
		const float ColGap = 26.0f * S;
		const float ColW = (ConW - ColGap) * 0.5f;
		const float RowH = 40.0f * S;
		for (int32 i = 0; i < NumRows; ++i)
		{
			const int32 Col = i / RowsPerCol;
			const int32 Row = i % RowsPerCol;
			const float X = ConX0 + Col * (ColW + ColGap);
			const float Y = ListTop + Row * RowH;
			// Translate key names that are Russian words.
			FString ShownKey(Rows[i].Key);
			if (ShownKey == TEXT("ЛКМ"))
			{
				ShownKey = LocalizedKey(TEXT("ЛКМ"), TEXT("LMB"));
			}
			else if (ShownKey == TEXT("Колесо мыши"))
			{
				ShownKey = LocalizedKey(TEXT("Колесо мыши"), TEXT("Mouse wheel"));
			}
			const float KeyPx = 15.0f * S;
			const float ChipW = FMath::Max(46.0f * S, DlgTextW(ShownKey, KeyPx, true) + 24.0f * S);
			const float ChipH = 30.0f * S;
			const float Cy = Y + RowH * 0.5f - 2.0f * S;
			DlgRound(F, X, Cy - ChipH * 0.5f, ChipW, ChipH, 7.0f * S, FLinearColor(0.07f, 0.08f, 0.10f, 0.85f), WhiteA(0.14f), 1.0f);
			DlgTextMid(F, X + ChipW * 0.5f, Cy, KeyPx, ShownKey, ExoUI::ColText, true, 0.5f);
			const FString Desc = ExoLoc::Tr(Rows[i].Ru, Rows[i].En);
			DlgTextMid(F, X + ChipW + 14.0f * S, Cy, 17.0f * S, ExoUI::Ellipsize(Desc, 17.0f * S, false, ColW - ChipW - 16.0f * S), ExoUI::ColTextDim);
		}
		DlgText(F, ConX0, FY - 44.0f * S, 15.0f * S, LocalizedKey(TEXT("Назначения клавиш заданы в Config/DefaultInput.ini (только для чтения)."), TEXT("Key bindings come from Config/DefaultInput.ini (read-only).")), ExoUI::ColTextFaint);
	}
	else if (Cat == 3)
	{
		// Network info
		AExoPlayerController* PC = U->GetExoPC();
		AExoWorldManager* Manager = U->GetWorldManager();
		UWorld* World = U->GetWorld();
		FLinearColor DotCol;
		const FString Status = GetNetStatus(DotCol);
		const ENetMode Mode = World ? World->GetNetMode() : NM_Standalone;
		FString ModeStr = LocalizedKey(TEXT("Автономная игра"), TEXT("Single-player"));
		if (Mode == NM_ListenServer) { ModeStr = LocalizedKey(TEXT("Хост (listen-сервер)"), TEXT("Host (listen server)")); }
		else if (Mode == NM_Client) { ModeStr = LocalizedKey(TEXT("Клиент"), TEXT("Client")); }
		else if (Mode == NM_DedicatedServer) { ModeStr = LocalizedKey(TEXT("Выделенный сервер"), TEXT("Dedicated server")); }
		const int32 Players = World && World->GetGameState() ? World->GetGameState()->PlayerArray.Num() : 1;
		float PingMs = -1.0f;
		if (PC && PC->PlayerState && Mode == NM_Client)
		{
			const float PingSec = PC->PlayerState->GetPingInMilliseconds();
			if (FMath::IsFinite(PingSec) && PingSec > 0.0f)
			{
				PingMs = PingSec * 1000.0f;
			}
		}
		const FString WorldStr = Manager ? FString::Printf(TEXT("%s · %s %u"), *Manager->GetSaveSlot(), *LocalizedKey(TEXT("сид"), TEXT("seed")), Manager->GetWorldSeed()) : FString(TEXT("—"));

		struct FInfoRow { FString Label; FString Value; FLinearColor Dot; };
		const TArray<FInfoRow> Info = {
			{ LocalizedKey(TEXT("Псевдоним"), TEXT("Display name")), GetProfileName(), FLinearColor::Transparent },
			{ LocalizedKey(TEXT("Состояние сети"), TEXT("Network status")), Status, DotCol },
			{ LocalizedKey(TEXT("Режим сети"), TEXT("Network mode")), ModeStr, FLinearColor::Transparent },
			{ LocalizedKey(TEXT("Игроков в сессии"), TEXT("Players in session")), FString::FromInt(FMath::Max(1, Players)), FLinearColor::Transparent },
			{ LocalizedKey(TEXT("Задержка (пинг)"), TEXT("Latency (ping)")), PingMs >= 0.0f ? FString::Printf(TEXT("%.0f мс"), PingMs) : FString(TEXT("—")), FLinearColor::Transparent },
			{ LocalizedKey(TEXT("Текущий мир"), TEXT("Current world")), WorldStr, FLinearColor::Transparent },
		};
		float Y = Top - 4.0f * S;
		for (const FInfoRow& R : Info)
		{
			DlgRound(F, ConX0 - 12.0f * S, Y, ConW + 24.0f * S, 46.0f * S, 10.0f * S, FLinearColor(0.055f, 0.062f, 0.076f, 0.55f), WhiteA(0.06f), 1.0f);
			DlgTextMid(F, ConX0 + 6.0f * S, Y + 23.0f * S, 18.0f * S, R.Label, ExoUI::ColTextDim);
			const float ValW = DlgTextW(R.Value, 18.0f * S, true);
			DlgTextMid(F, ConX1 - 6.0f * S, Y + 23.0f * S, 18.0f * S, R.Value, ExoUI::ColText, true, 1.0f);
			if (R.Dot.A > 0.01f)
			{
				DlgCircle(F, ConX1 - 12.0f * S - ValW - 14.0f * S, Y + 23.0f * S, 5.0f * S, R.Dot);
			}
			Y += 54.0f * S;
		}
		const TArray<FString> Hints = {
			LocalizedKey(TEXT("Создать сервер или подключиться к другу можно в главном меню: «Сетевая игра», а также в игре: Esc, затем «Открыть мир для сети»."), TEXT("Hosting or joining a friend is available in the main menu: \"Multiplayer\", and in-game via Esc, then \"Open world to LAN\".")),
			LocalizedKey(TEXT("В «Сетевая игра» можно поднять новый сервер или открыть для сети сохранённый локальный мир — прогресс и слот сохраняются."), TEXT("In \"Multiplayer\" you can host a new server or open a saved local world to LAN — progress and the slot are kept.")),
			LocalizedKey(TEXT("Для игры через интернет используйте RadminVPN или локальную сеть и указывайте адрес хоста: 7777."), TEXT("For online play use RadminVPN or a LAN and connect to the host address on port 7777.")),
			LocalizedKey(TEXT("Выделенный сервер запускается скриптом Scripts/run_server.ps1 (порт 7777 по умолчанию)."), TEXT("A dedicated server runs via Scripts/run_server.ps1 (port 7777 by default).")),
		};
		Y += 4.0f * S;
		for (const FString& Hint : Hints)
		{
			DlgCircle(F, ConX0 + 6.0f * S, Y + 9.0f * S, 3.0f * S, MulA(ExoUI::ColAccent, 0.85f));
			DlgText(F, ConX0 + 20.0f * S, Y, 16.0f * S, ExoUI::Ellipsize(Hint, 16.0f * S, false, ConW - 24.0f * S), ExoUI::ColTextDim);
			Y += 27.0f * S;
		}
	}
	else
	{
		// Interface
		DlgText(F, ConX0, Top, 17.0f * S, LocalizedKey(TEXT("Язык интерфейса"), TEXT("Interface language")), ExoUI::ColTextDim);
		const FString Langs[2] = { LocalizedKey(TEXT("Русский"), TEXT("Русский")), TEXT("English") };
		const float ChipW = 190.0f * S, ChipH = 46.0f * S, ChipGap = 12.0f * S;
		const float ChipY = Top + 32.0f * S;
		const int32 Active = ExoLoc::GetLanguage() == EExoLanguage::English ? 1 : 0;
		for (int32 i = 0; i < 2; ++i)
		{
			const float X = ConX0 + i * (ChipW + ChipGap);
			DrawChipButton(F, X, ChipY, ChipW, ChipH, Langs[i], Active == i, IsHover(X, ChipY, ChipW, ChipH), 18.0f * S);
			AddHit(X, ChipY, ChipW, ChipH, EHit::LangChip, i);
		}
		const float HY = ChipY + ChipH + 16.0f * S;
		DlgText(F, ConX0, HY, 16.0f * S, LocalizedKey(TEXT("Язык переключается сразу и сохраняется автоматически. Русский — основной, English — дополнительный."), TEXT("The language switches instantly and is saved automatically. Russian is primary, English is secondary.")), ExoUI::ColTextFaint);
		DlgRect(F, ConX0, HY + 36.0f * S, ConW, 1.0f, WhiteA(0.07f));

		// Live preview of the localized UI.
		const float PY2 = HY + 56.0f * S;
		DlgText(F, ConX0, PY2, 17.0f * S, LocalizedKey(TEXT("Предпросмотр"), TEXT("Preview")), ExoUI::ColTextDim);
		const FString Sample = LocalizedKey(TEXT("Инвентарь"), TEXT("Inventory"));
		const FString Tabs[3] = {
			LocalizedKey(TEXT("Все"), TEXT("All")), LocalizedKey(TEXT("Крафт"), TEXT("Craft")), LocalizedKey(TEXT("Строительство"), TEXT("Build")),
		};
		DlgShadow(C, ConX0, PY2 + 30.0f * S, 520.0f * S, 196.0f * S, 14.0f * S, 14.0f * S, 0.40f);
		DlgRound(F, ConX0, PY2 + 30.0f * S, 520.0f * S, 196.0f * S, 14.0f * S, FLinearColor(0.035f, 0.04f, 0.05f, 0.88f), WhiteA(0.10f), 1.0f);
		DlgIcon(F, ConX0 + 34.0f * S, PY2 + 62.0f * S, 22.0f * S, TEXT("bag"), ExoUI::ColAccent, 2.0f * S);
		DlgTextMid(F, ConX0 + 56.0f * S, PY2 + 62.0f * S, 21.0f * S, Sample, ExoUI::ColText, true);
		float TX = ConX0 + 22.0f * S;
		for (int32 i = 0; i < 3; ++i)
		{
			const float TW = DlgTextW(Tabs[i], 16.0f * S, true) + 26.0f * S;
			if (i == 0)
			{
				DlgRound(F, TX, PY2 + 88.0f * S, TW, 30.0f * S, 8.0f * S, MulA(ExoUI::ColAccent, 0.18f));
				DlgTextMid(F, TX + TW * 0.5f, PY2 + 103.0f * S, 16.0f * S, Tabs[i], ExoUI::ColAccent, true, 0.5f);
			}
			else
			{
				DlgTextMid(F, TX + TW * 0.5f, PY2 + 103.0f * S, 16.0f * S, Tabs[i], ExoUI::ColTextDim, false, 0.5f);
			}
			TX += TW + 6.0f * S;
		}
		DlgRect(F, ConX0 + 22.0f * S, PY2 + 126.0f * S, 476.0f * S, 1.0f, WhiteA(0.07f));
		// sample item tiles
		for (int32 i = 0; i < 4; ++i)
		{
			const float SlotX = ConX0 + 22.0f * S + i * 66.0f * S;
			const float SlotY = PY2 + 140.0f * S;
			DlgRound(F, SlotX, SlotY, 58.0f * S, 58.0f * S, 10.0f * S, ExoUI::ColSlot, i == 0 ? ExoUI::ColAccent : WhiteA(0.10f), i == 0 ? 1.5f : 1.0f);
			static const TCHAR* Ids[4] = { TEXT("tool_pickaxe"), TEXT("wood_log"), TEXT("stone"), TEXT("gem") };
			// Item icons are textured boxes: draw them one layer above the slot tiles.
			ExoUI::DrawItemIcon(F.Out, F.Layer + 1, F.Geo, FVector2D(SlotX + 29.0f * S, SlotY + 29.0f * S), 46.0f * S, FName(Ids[i]), FLinearColor::White, 1.0f);
		}
		DlgTextMid(F, ConX0 + 310.0f * S, PY2 + 158.0f * S, 16.0f * S, LocalizedKey(TEXT("Камень"), TEXT("Stone")), ExoUI::ColText, true);
		DlgTextMid(F, ConX0 + 310.0f * S, PY2 + 184.0f * S, 14.0f * S, LocalizedKey(TEXT("Природный материал"), TEXT("Natural material")), ExoUI::ColTextDim);
	}

	// ---- footer
	const float BtnH = 48.0f * S;
	const float FootY = FY + 22.0f * S;
	{
		const float ResetW = 196.0f * S;
		const bool bHover = IsHover(PX + 26.0f * S, FootY, ResetW, BtnH);
		DrawFooterButton(F, PX + 26.0f * S, FootY, ResetW, BtnH, TEXT("rotate"), LocalizedKey(TEXT("Сбросить"), TEXT("Reset")), false, true, bHover, 18.0f * S);
		AddHit(PX + 26.0f * S, FootY, ResetW, BtnH, EHit::SettingsReset, 0);
	}
	{
		const float ApplyW = 214.0f * S;
		const float ApplyX = PX + PW - 26.0f * S - ApplyW;
		const bool bHover = IsHover(ApplyX, FootY, ApplyW, BtnH);
		DrawFooterButton(F, ApplyX, FootY, ApplyW, BtnH, TEXT("check"), LocalizedKey(TEXT("Применить"), TEXT("Apply")), true, true, bHover, 18.0f * S);
		AddHit(ApplyX, FootY, ApplyW, BtnH, EHit::SettingsApply, 0);
	}

	DrawNotice(C, PX + PW * 0.5f + 150.0f * S, FY - 4.0f * S);
}

// ============================================================================ network page

void SExoMainMenu::PaintNetwork(const FCtx& C, float PX, float PY, float PW, float PH, float FY)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const float S = C.S;
	DrawPanelChrome(C, PX, PY, PW, PH, TEXT("globe"), LocalizedKey(TEXT("Сетевая игра"), TEXT("Multiplayer")));

	const int32 Fg = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, Fg };

	// Stage 5.6: the two action cards are slightly shorter than before so the «Создать сервер из сохранённого мира»
	// block fits between them and the notice line. Every coordinate is panel-relative and scaled by S (1280×720 and
	// 1920×1080 both fit inside the 1420×830 dialog).
	const float CardY = PY + 100.0f * S;
	const float CardH = 372.0f * S;
	const float CardW = (PW - 52.0f * S - 24.0f * S) * 0.5f;
	const float CardLX = PX + 26.0f * S;
	const float CardRX = CardLX + CardW + 24.0f * S;

	auto DrawCard = [&](float X, const FString& Title, const TCHAR* IconId)
	{
		DlgRound(C, X, CardY, CardW, CardH, 16.0f * S, FLinearColor(0.058f, 0.066f, 0.082f, 0.72f), WhiteA(0.09f), 1.0f);
		DlgRound(F, X + 26.0f * S, CardY + 24.0f * S, 40.0f * S, 40.0f * S, 11.0f * S, MulA(ExoUI::ColAccent, 0.16f), MulA(ExoUI::ColAccentLine, 0.55f), 1.0f);
		DlgIcon(F, X + 46.0f * S, CardY + 44.0f * S, 22.0f * S, IconId, ExoUI::ColAccent, 2.0f * S);
		DlgTextMid(F, X + 80.0f * S, CardY + 44.0f * S, 24.0f * S, Title, ExoUI::ColText, true);
	};

	// ---- host card (new world)
	DrawCard(CardLX, LocalizedKey(TEXT("Создать сервер"), TEXT("Host a server")), TEXT("globe"));
	{
		const float IX = CardLX + 28.0f * S;
		const float IW = CardW - 56.0f * S;
		const float BtnY = CardY + CardH - 48.0f * S - 22.0f * S;
		DlgText(F, IX, CardY + 84.0f * S, 17.0f * S, ExoUI::Ellipsize(LocalizedKey(TEXT("Откройте свой мир для друзей по RadminVPN или локальной сети."), TEXT("Open your world to friends over RadminVPN or LAN.")), 17.0f * S, false, IW), ExoUI::ColTextDim);
		DlgText(F, IX, CardY + 108.0f * S, 17.0f * S, ExoUI::Ellipsize(LocalizedKey(TEXT("Сервер запустится в отдельном слоте с новым миром."), TEXT("The server starts in its own slot with a fresh world.")), 17.0f * S, false, IW), ExoUI::ColTextDim);

		const float FieldY = CardY + 168.0f * S;
		const float SeedW = 248.0f * S;
		const float SlotW = IW - SeedW - 18.0f * S;
		DlgText(F, IX, CardY + 142.0f * S, 15.0f * S, LocalizedKey(TEXT("Сид мира"), TEXT("World seed")), ExoUI::ColTextDim);
		DrawField(F, IX, FieldY, SeedW, 46.0f * S, EField::Seed, SeedText, TEXT("12346"), 19.0f * S);
		DlgText(F, IX + SeedW + 18.0f * S, CardY + 142.0f * S, 15.0f * S, LocalizedKey(TEXT("Слот сохранения"), TEXT("Save slot")), ExoUI::ColTextDim);
		DrawField(F, IX + SeedW + 18.0f * S, FieldY, SlotW, 46.0f * S, EField::Slot, SlotText, TEXT("MP_Server"), 19.0f * S);

		DlgText(F, IX, CardY + 228.0f * S, 15.0f * S, ExoUI::Ellipsize(LocalizedKey(TEXT("Слот: латиница, цифры, «_» и «-». Мир создаётся заново."), TEXT("Slot: letters, digits, \"_\" and \"-\". The world is regenerated.")), 15.0f * S, false, IW), ExoUI::ColTextFaint);
		const bool bHover = IsHover(IX, BtnY, 280.0f * S, 48.0f * S);
		DrawFooterButton(F, IX, BtnY, 280.0f * S, 48.0f * S, TEXT("play"), LocalizedKey(TEXT("Запустить сервер"), TEXT("Start server")), true, true, bHover, 18.0f * S);
		AddHit(IX, BtnY, 280.0f * S, 48.0f * S, EHit::HostBtn, 0);
	}

	// ---- join card
	DrawCard(CardRX, LocalizedKey(TEXT("Подключиться"), TEXT("Join a server")), TEXT("signal"));
	{
		const float IX = CardRX + 28.0f * S;
		const float IW = CardW - 56.0f * S;
		const float BtnY = CardY + CardH - 48.0f * S - 22.0f * S;
		DlgText(F, IX, CardY + 84.0f * S, 17.0f * S, ExoUI::Ellipsize(LocalizedKey(TEXT("Введите адрес сервера в формате IP:порт."), TEXT("Enter the server address as IP:port.")), 17.0f * S, false, IW), ExoUI::ColTextDim);
		DlgText(F, IX, CardY + 108.0f * S, 17.0f * S, ExoUI::Ellipsize(LocalizedKey(TEXT("Хост должен заранее запустить сервер или игру по сети."), TEXT("The host must already be running a server or LAN game.")), 17.0f * S, false, IW), ExoUI::ColTextDim);

		DlgText(F, IX, CardY + 142.0f * S, 15.0f * S, LocalizedKey(TEXT("Адрес сервера"), TEXT("Server address")), ExoUI::ColTextDim);
		DrawField(F, IX, CardY + 168.0f * S, IW, 46.0f * S, EField::IP, IpText, TEXT("127.0.0.1:7777"), 19.0f * S);

		DlgText(F, IX, CardY + 228.0f * S, 15.0f * S, ExoUI::Ellipsize(LocalizedKey(TEXT("Пример: 192.168.0.10:7777 или 26.12.34.56:7777 (RadminVPN)."), TEXT("Example: 192.168.0.10:7777 or 26.12.34.56:7777 (RadminVPN).")), 15.0f * S, false, IW), ExoUI::ColTextFaint);
		const bool bHover = IsHover(IX, BtnY, 260.0f * S, 48.0f * S);
		DrawFooterButton(F, IX, BtnY, 260.0f * S, 48.0f * S, TEXT("globe"), LocalizedKey(TEXT("Подключиться"), TEXT("Connect")), true, true, bHover, 18.0f * S);
		AddHit(IX, BtnY, 260.0f * S, 48.0f * S, EHit::JoinBtn, 0);
	}

	// ---- Stage 5.6: «Создать сервер из сохранённого мира» (host a saved local world as a listen server)
	{
		const TArray<FExoSaveInfo>& Saves = U->GetSaves();
		const float BlockX = PX + 26.0f * S;
		const float BlockY = CardY + CardH + 16.0f * S;
		const float BlockW = PW - 52.0f * S;
		const float BlockH = FY - 10.0f * S - BlockY;
		DlgRound(C, BlockX, BlockY, BlockW, BlockH, 16.0f * S, FLinearColor(0.058f, 0.066f, 0.082f, 0.72f), WhiteA(0.09f), 1.0f);

		// header: icon tile + title + subtitle (right aligned)
		DlgRound(F, BlockX + 18.0f * S, BlockY + 12.0f * S, 34.0f * S, 34.0f * S, 10.0f * S, MulA(ExoUI::ColAccent, 0.16f), MulA(ExoUI::ColAccentLine, 0.55f), 1.0f);
		DlgIcon(F, BlockX + 35.0f * S, BlockY + 29.0f * S, 19.0f * S, TEXT("save"), ExoUI::ColAccent, 1.9f * S);
		DlgTextMid(F, BlockX + 62.0f * S, BlockY + 29.0f * S, 21.0f * S, LocalizedKey(TEXT("Создать сервер из сохранённого мира"), TEXT("Host a saved local world")), ExoUI::ColText, true);
		DlgTextMid(F, BlockX + BlockW - 20.0f * S, BlockY + 29.0f * S, 14.0f * S,
			ExoUI::Ellipsize(LocalizedKey(TEXT("Мир загрузится как есть · прогресс и слот сохраняются"), TEXT("The world loads as-is · progress and slot are kept")), 14.0f * S, false, BlockW * 0.42f),
			ExoUI::ColTextFaint, false, 1.0f);

		// list (left): 5 compact rows, 30 high, 4 gap → viewport 166 * S
		const float ListX = BlockX + 18.0f * S;
		const float ListY = BlockY + 52.0f * S;
		const float ColW = 316.0f * S; // right column (selection summary + «Открыть для сети»)
		const float ListW = BlockW - 36.0f * S - ColW - 16.0f * S;
		const float RowH = 30.0f * S;
		const float RowGap = 4.0f * S;
		const int32 VisibleRows = 5;
		const float ViewH = VisibleRows * RowH + (VisibleRows - 1) * RowGap;
		const float Step = RowH + RowGap;
		const int32 NumSaves = Saves.Num();
		const float TotalH = NumSaves > 0 ? NumSaves * Step - RowGap : 0.0f;
		const float MaxScroll = FMath::Max(0.0f, TotalH - ViewH);
		NetSaveScroll = FMath::Clamp(NetSaveScroll, 0.0f, MaxScroll);
		if (SelectedNetSave >= NumSaves)
		{
			SelectedNetSave = -1;
		}

		if (NumSaves == 0)
		{
			const float MidX = ListX + ListW * 0.5f;
			const float MidY = ListY + ViewH * 0.5f - 10.0f * S;
			DlgIcon(F, MidX - 104.0f * S, MidY, 24.0f * S, TEXT("save"), WhiteA(0.24f), 2.0f * S);
			DlgTextMid(F, MidX - 84.0f * S, MidY, 18.0f * S, LocalizedKey(TEXT("Сохранённых миров нет"), TEXT("No saved worlds yet")), ExoUI::ColTextDim, true);
			DlgTextMid(F, MidX, MidY + 26.0f * S, 14.0f * S,
				ExoUI::Ellipsize(LocalizedKey(TEXT("Создайте мир на странице «Сохранения» или запустите новый сервер выше."), TEXT("Create a world on the \"Saves\" page or start a new server above.")), 14.0f * S, false, ListW),
				ExoUI::ColTextFaint, false, 0.5f);
		}
		else
		{
			const int32 ListHitStart = Hits.Num();
			C.Out.PushClip(FSlateClippingZone(C.Geo.ToPaintGeometry(FVector2D(ListW + 1.0f * S, ViewH + 1.0f * S), FSlateLayoutTransform(FVector2D(ListX, ListY)))));
			for (int32 Idx = 0; Idx < NumSaves; ++Idx)
			{
				const float Y = ListY + Idx * Step - NetSaveScroll;
				if (Y + RowH < ListY - 1.0f || Y > ListY + ViewH + 1.0f)
				{
					continue;
				}
				const FExoSaveInfo& Save = Saves[Idx];
				const bool bSel = Idx == SelectedNetSave;
				const bool bHover = IsHover(ListX, Y, ListW, RowH);
				if (bSel)
				{
					DlgRound(C, ListX, Y, ListW, RowH, 8.0f * S, FLinearColor(0.125f, 0.138f, 0.165f, 0.94f), ExoUI::ColAccent, 1.6f * S);
				}
				else
				{
					DlgRound(C, ListX, Y, ListW, RowH, 8.0f * S,
						bHover ? FLinearColor(0.10f, 0.11f, 0.135f, 0.86f) : FLinearColor(0.045f, 0.052f, 0.066f, 0.78f),
						bHover ? WhiteA(0.20f) : WhiteA(0.07f), 1.0f);
				}
				const float MidY = Y + RowH * 0.5f;
				DlgCircle(F, ListX + 14.0f * S, MidY, 3.5f * S, bSel ? ExoUI::ColAccent : WhiteA(0.22f));
				const float NameX = ListX + 26.0f * S;
				const float NameW = 200.0f * S;
				DlgTextMid(F, NameX, MidY, 16.0f * S, ExoUI::Ellipsize(Save.DisplayName, 16.0f * S, true, NameW), ExoUI::ColText, true);
				DlgTextMid(F, NameX + NameW + 10.0f * S, MidY, 14.0f * S, LocUInt(TEXT("сид %u"), TEXT("seed %u"), Save.Seed), ExoUI::ColAccent, false);
				const FString DateStr = Save.Modified.GetTicks() > 0 ? Save.Modified.ToString(TEXT("%d.%m.%Y  %H:%M")) : FString(TEXT("—"));
				DlgTextMid(F, NameX + NameW + 112.0f * S, MidY, 14.0f * S, DateStr, ExoUI::ColTextDim, false);
				DlgTextMid(F, ListX + ListW - 12.0f * S, MidY, 14.0f * S, FormatBytes(Save.SizeBytes), ExoUI::ColTextDim, false, 1.0f);
				AddHit(ListX, Y, ListW, RowH, EHit::NetSaveEntry, Idx);
			}
			C.Out.PopClip();

			// Clamp every hit created by the list to the list viewport (scrolled rows can extend above/below it).
			for (int32 i = ListHitStart; i < Hits.Num(); ++i)
			{
				FHit& H = Hits[i];
				const float L = FMath::Max(H.Rect.Left, ListX);
				const float T = FMath::Max(H.Rect.Top, ListY);
				const float R = FMath::Min(H.Rect.Right, ListX + ListW);
				const float B = FMath::Min(H.Rect.Bottom, ListY + ViewH);
				if (R > L + 1.0f && B > T + 1.0f)
				{
					H.Rect = FSlateRect(L, T, R, B);
				}
				else
				{
					H.Type = EHit::None;
				}
			}

			// scrollbar when the list overflows
			if (MaxScroll > 0.5f)
			{
				const float BarX = ListX + ListW + 5.0f * S;
				const float TrackW = 4.0f * S;
				DlgRound(C, BarX, ListY, TrackW, ViewH, TrackW * 0.5f, WhiteA(0.06f));
				const float ThumbH = FMath::Clamp(ViewH * ViewH / FMath::Max(TotalH, 1.0f), 28.0f * S, ViewH);
				const float ThumbY = ListY + (ViewH - ThumbH) * (NetSaveScroll / MaxScroll);
				DlgRound(C, BarX, ThumbY, TrackW, ThumbH, TrackW * 0.5f, MulA(ExoUI::ColAccent, 0.85f));
			}
		}

		// right column: selection summary + «Открыть для сети» button + hints
		const float RX = BlockX + BlockW - 18.0f * S - ColW;
		const FExoSaveInfo* SelSave = (SelectedNetSave >= 0 && Saves.IsValidIndex(SelectedNetSave)) ? &Saves[SelectedNetSave] : nullptr;
		DlgText(F, RX, BlockY + 56.0f * S, 17.0f * S,
			ExoUI::Ellipsize(SelSave ? LocStr(TEXT("Выбран: %s"), TEXT("Selected: %s"), SelSave->Slot) : FString(LocalizedKey(TEXT("Сохранение не выбрано"), TEXT("No saved world selected"))), 17.0f * S, true, ColW),
			SelSave ? ExoUI::ColText : ExoUI::ColTextFaint, true);
		DlgText(F, RX, BlockY + 80.0f * S, 14.0f * S,
			SelSave ? ExoUI::Ellipsize(LocUInt(TEXT("Сид мира: %u · мир откроется для друзей по вашему IP:7777"), TEXT("World seed: %u · friends join via your IP:7777"), SelSave->Seed), 14.0f * S, false, ColW)
				: FString(LocalizedKey(TEXT("Нажмите на строку слева, затем «Открыть для сети»"), TEXT("Click a row on the left, then \"Host selected world\""))),
			ExoUI::ColTextDim);
		const float BtnY = BlockY + 110.0f * S;
		const bool bCanHost = SelSave != nullptr;
		const bool bHoverHost = IsHover(RX, BtnY, ColW, 46.0f * S);
		DrawFooterButton(F, RX, BtnY, ColW, 46.0f * S, TEXT("globe"), LocalizedKey(TEXT("Открыть для сети"), TEXT("Host selected world")), true, bCanHost, bHoverHost && bCanHost, 18.0f * S);
		AddHit(RX, BtnY, ColW, 46.0f * S, EHit::NetHostSavedBtn, 0);
		DlgText(F, RX, BlockY + 166.0f * S, 14.0f * S,
			ExoUI::Ellipsize(LocalizedKey(TEXT("Друзья подключатся по адресу <ваш IP>:7777 в «Подключиться»"), TEXT("Friends connect to <your IP>:7777 via \"Connect\"")), 14.0f * S, false, ColW),
			ExoUI::ColTextFaint);
		DlgText(F, RX, BlockY + 187.0f * S, 14.0f * S,
			ExoUI::Ellipsize(LocalizedKey(TEXT("Прогресс сохраняется · слот не меняется · Radmin VPN / LAN"), TEXT("Progress is kept · slot unchanged · Radmin VPN / LAN")), 14.0f * S, false, ColW),
			ExoUI::ColTextFaint);
	}

	DrawNotice(C, PX + PW * 0.5f, PY + PH - 40.0f * S);
}

// ============================================================================ character page

void SExoMainMenu::PaintCharacter(const FCtx& C, float PX, float PY, float PW, float PH, float FY)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const float S = C.S;
	DrawPanelChrome(C, PX, PY, PW, PH, TEXT("user"), LocalizedKey(TEXT("Персонаж"), TEXT("Character")));

	const int32 Fg = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, Fg };
	const FLinearColor Accent = ExoUI::AccentForIndex(AccentIndex);
	const FLinearColor AccentLight = MixC(Accent, FLinearColor::White, 0.22f);
	const FLinearColor AccentDark = MixC(Accent, FLinearColor(0.0f, 0.0f, 0.0f, 1.0f), 0.42f);

	// ---- preview card
	const float CardX = PX + 36.0f * S;
	const float CardY = PY + 104.0f * S;
	const float CardW = 494.0f * S;
	const float CardH = 598.0f * S;
	DlgShadow(C, CardX, CardY, CardW, CardH, 18.0f * S, 18.0f * S, 0.45f);
	DlgGrad(C, CardX, CardY, CardW, CardH, FLinearColor(0.085f, 0.10f, 0.14f, 0.95f), FLinearColor(0.035f, 0.04f, 0.055f, 0.95f), true, 18.0f * S);
	DlgRound(C, CardX, CardY, CardW, CardH, 18.0f * S, FLinearColor::Transparent, WhiteA(0.10f), 1.0f);

	const float CX = CardX + CardW * 0.5f;
	const float RingCY = CardY + 250.0f * S;
	DlgCircle(F, CX, RingCY, 168.0f * S, MulA(Accent, 0.05f), MulA(Accent, 0.32f), 2.0f * S);
	DlgCircle(F, CX, RingCY, 128.0f * S, FLinearColor::Transparent, MulA(Accent, 0.16f), 1.5f * S);
	// decorative ticks around the outer ring
	for (int32 i = 0; i < 24; ++i)
	{
		const float A = FMath::DegreesToRadians(static_cast<float>(i) * 15.0f);
		const float R0 = 178.0f * S;
		const float R1 = (i % 6 == 0) ? 190.0f * S : 185.0f * S;
		DlgLine(F, CX + FMath::Cos(A) * R0, RingCY + FMath::Sin(A) * R0, CX + FMath::Cos(A) * R1, RingCY + FMath::Sin(A) * R1, MulA(Accent, i % 6 == 0 ? 0.55f : 0.25f), 2.0f * S);
	}

	// ---- silhouette (accent coloured, primitive shapes)
	const float BaseY = CardY + 506.0f * S;
	// floor shadow
	DlgRound(F, CX - 118.0f * S, BaseY - 8.0f * S, 236.0f * S, 28.0f * S, 14.0f * S, BlackA(0.42f));
	// backpack behind shoulders
	DlgRound(F, CX - 104.0f * S, BaseY - 286.0f * S, 208.0f * S, 96.0f * S, 30.0f * S, AccentDark);
	// legs
	DlgRound(F, CX - 72.0f * S, BaseY - 84.0f * S, 60.0f * S, 82.0f * S, 16.0f * S, AccentDark);
	DlgRound(F, CX + 12.0f * S, BaseY - 84.0f * S, 60.0f * S, 82.0f * S, 16.0f * S, AccentDark);
	DlgRound(F, CX - 78.0f * S, BaseY - 14.0f * S, 72.0f * S, 20.0f * S, 9.0f * S, MixC(AccentDark, FLinearColor::Black, 0.25f));
	DlgRound(F, CX + 6.0f * S, BaseY - 14.0f * S, 72.0f * S, 20.0f * S, 9.0f * S, MixC(AccentDark, FLinearColor::Black, 0.25f));
	// arms
	DlgRound(F, CX - 116.0f * S, BaseY - 288.0f * S, 38.0f * S, 176.0f * S, 19.0f * S, AccentDark);
	DlgRound(F, CX + 78.0f * S, BaseY - 288.0f * S, 38.0f * S, 176.0f * S, 19.0f * S, AccentDark);
	// torso
	DlgRound(F, CX - 82.0f * S, BaseY - 302.0f * S, 164.0f * S, 232.0f * S, 58.0f * S, Accent);
	DlgRound(F, CX - 82.0f * S, BaseY - 302.0f * S, 164.0f * S, 232.0f * S, 58.0f * S, FLinearColor::Transparent, MulA(AccentLight, 0.55f), 2.0f * S);
	// chest panel
	DlgRound(F, CX - 44.0f * S, BaseY - 236.0f * S, 88.0f * S, 86.0f * S, 16.0f * S, AccentDark, MulA(AccentLight, 0.35f), 1.5f * S);
	DlgCircle(F, CX - 16.0f * S, BaseY - 198.0f * S, 7.0f * S, AccentLight);
	DlgRound(F, CX + 2.0f * S, BaseY - 204.0f * S, 30.0f * S, 10.0f * S, 5.0f * S, MulA(AccentLight, 0.75f));
	DlgRound(F, CX - 30.0f * S, BaseY - 176.0f * S, 60.0f * S, 8.0f * S, 4.0f * S, MulA(AccentLight, 0.45f));
	// belt
	DlgRect(F, CX - 82.0f * S, BaseY - 92.0f * S, 164.0f * S, 14.0f * S, AccentDark);
	DlgRound(F, CX - 12.0f * S, BaseY - 96.0f * S, 24.0f * S, 22.0f * S, 5.0f * S, AccentLight);
	// shoulder pads
	DlgRound(F, CX - 104.0f * S, BaseY - 300.0f * S, 52.0f * S, 40.0f * S, 18.0f * S, AccentLight);
	DlgRound(F, CX + 52.0f * S, BaseY - 300.0f * S, 52.0f * S, 40.0f * S, 18.0f * S, AccentLight);
	// neck
	DlgRect(F, CX - 22.0f * S, BaseY - 318.0f * S, 44.0f * S, 26.0f * S, AccentDark);
	// head + visor
	const float HeadCY = BaseY - 362.0f * S;
	DlgCircle(F, CX, HeadCY, 58.0f * S, AccentLight);
	DlgCircle(F, CX, HeadCY, 58.0f * S, FLinearColor::Transparent, MulA(FLinearColor::White, 0.30f), 2.0f * S);
	DlgRound(F, CX - 38.0f * S, HeadCY - 16.0f * S, 76.0f * S, 32.0f * S, 16.0f * S, FLinearColor(0.045f, 0.055f, 0.075f, 0.96f));
	DlgRound(F, CX - 26.0f * S, HeadCY - 10.0f * S, 30.0f * S, 7.0f * S, 3.5f * S, MulA(AccentLight, 0.80f));
	// antenna
	DlgLine(F, CX + 42.0f * S, HeadCY - 42.0f * S, CX + 54.0f * S, HeadCY - 70.0f * S, AccentLight, 3.0f * S);
	DlgCircle(F, CX + 55.0f * S, HeadCY - 73.0f * S, 6.0f * S, AccentLight);

	// name under the silhouette
	DlgTextMid(F, CX, CardY + CardH - 34.0f * S, 23.0f * S, ExoUI::Ellipsize(NameText.TrimStartAndEnd().IsEmpty() ? GetProfileName() : NameText, 23.0f * S, true, CardW - 60.0f * S), ExoUI::ColText, true, 0.5f, true);

	// ---- right column
	const float RX = CardX + CardW + 46.0f * S;
	const float RW = PX + PW - 40.0f * S - RX;

	DlgText(F, RX, PY + 122.0f * S, 18.0f * S, LocalizedKey(TEXT("Имя персонажа"), TEXT("Character name")), ExoUI::ColTextDim);
	DrawField(F, RX, PY + 152.0f * S, RW - 96.0f * S, 56.0f * S, EField::Name, NameText, LocalizedKey(TEXT("Выживший"), TEXT("Survivor")), 22.0f * S);
	DlgTextMid(F, RX + RW, PY + 180.0f * S, 15.0f * S, FString::Printf(TEXT("%d / 20"), FMath::Min(20, NameText.Len())), ExoUI::ColTextFaint, false, 1.0f);

	DlgText(F, RX, PY + 244.0f * S, 18.0f * S, LocalizedKey(TEXT("Акцентный цвет"), TEXT("Accent colour")), ExoUI::ColTextDim);
	const int32 NumAcc = ExoUI::NumAccents();
	for (int32 i = 0; i < NumAcc; ++i)
	{
		const float SX = RX + 36.0f * S + i * 86.0f * S;
		const float SY = PY + 326.0f * S;
		const bool bSel = static_cast<int32>(AccentIndex) == i;
		const bool bHover = IsHover(SX - 34.0f * S, SY - 34.0f * S, 68.0f * S, 68.0f * S);
		const FLinearColor Col = ExoUI::AccentForIndex(static_cast<uint8>(i));
		if (bSel)
		{
			DlgCircle(F, SX, SY, 38.0f * S, MulA(Col, 0.18f), FLinearColor::White, 3.0f * S);
		}
		else if (bHover)
		{
			DlgCircle(F, SX, SY, 36.0f * S, FLinearColor::Transparent, WhiteA(0.55f), 2.0f * S);
		}
		DlgCircle(F, SX, SY, 27.0f * S, MulA(Col, bHover || bSel ? 1.0f : 0.88f));
		if (bSel)
		{
			DlgIcon(F, SX, SY, 22.0f * S, TEXT("check"), FLinearColor(0.04f, 0.045f, 0.05f, 0.92f), 3.0f * S);
		}
		AddHit(SX - 34.0f * S, SY - 34.0f * S, 68.0f * S, 68.0f * S, EHit::AccentSwatch, i);
	}
	DlgCircle(F, RX + 14.0f * S, PY + 404.0f * S, 7.0f * S, Accent);
	DlgTextMid(F, RX + 30.0f * S, PY + 404.0f * S, 21.0f * S, FString(ExoUI::AccentName(AccentIndex)), ExoUI::ColText, true);

	DlgText(F, RX, PY + 438.0f * S, 17.0f * S, LocalizedKey(TEXT("Имя и цвет видны другим игрокам в чате и списке игроков."), TEXT("Your name and colour are visible to other players in chat and the player list.")), ExoUI::ColTextDim);

	// chat preview
	DlgText(F, RX, PY + 492.0f * S, 16.0f * S, LocalizedKey(TEXT("Предпросмотр в чате"), TEXT("Chat preview")), ExoUI::ColTextFaint);
	const float PillY = PY + 518.0f * S;
	DlgRound(F, RX, PillY, RW, 54.0f * S, 12.0f * S, FLinearColor(0.05f, 0.057f, 0.07f, 0.80f), WhiteA(0.09f), 1.0f);
	{
		const float MidY = PillY + 27.0f * S;
		float TX = RX + 18.0f * S;
		const FString Time = TEXT("[12:00]");
		DlgTextMid(F, TX, MidY, 17.0f * S, Time, ExoUI::ColTextFaint);
		TX += DlgTextW(Time, 17.0f * S, false) + 10.0f * S;
		const FString ShownName = NameText.TrimStartAndEnd().IsEmpty() ? GetProfileName() : NameText.TrimStartAndEnd();
		const FString ClippedName = ExoUI::Ellipsize(ShownName, 17.0f * S, true, RW * 0.4f);
		DlgTextMid(F, TX, MidY, 17.0f * S, ClippedName, MixC(Accent, FLinearColor::White, 0.25f), true);
		TX += DlgTextW(ClippedName, 17.0f * S, true) + 6.0f * S;
		DlgTextMid(F, TX, MidY, 17.0f * S, LocalizedKey(TEXT(": Привет, мир! Как дела на планете?"), TEXT(": Hello, world! How is the planet treating you?")), ExoUI::ColText);
	}

	// ---- footer
	const float BtnH = 48.0f * S;
	const float FootY = FY + 22.0f * S;
	{
		const bool bHover = IsHover(PX + 26.0f * S, FootY, 176.0f * S, BtnH);
		DrawFooterButton(F, PX + 26.0f * S, FootY, 176.0f * S, BtnH, TEXT("back"), LocalizedKey(TEXT("Назад"), TEXT("Back")), false, true, bHover, 18.0f * S);
		AddHit(PX + 26.0f * S, FootY, 176.0f * S, BtnH, EHit::BackBtn, 0);
	}
	{
		const float PrimW = 226.0f * S;
		const float PrimX = PX + PW - 26.0f * S - PrimW;
		const bool bHover = IsHover(PrimX, FootY, PrimW, BtnH);
		DrawFooterButton(F, PrimX, FootY, PrimW, BtnH, TEXT("check"), LocalizedKey(TEXT("Сохранить"), TEXT("Save")), true, true, bHover, 18.0f * S);
		AddHit(PrimX, FootY, PrimW, BtnH, EHit::CharSave, 0);
	}

	DrawNotice(C, PX + PW * 0.5f, FY - 6.0f * S);
}

// ============================================================================ pause page

void SExoMainMenu::PaintPause(const FCtx& C)
{
	UExoUISubsystem* U = UI.Get();
	if (!U)
	{
		return;
	}
	const float S = C.S, W = C.W, H = C.H;
	const int32 Fg = C.Layer + 1;
	const FCtx F{ C.Out, C.Geo, C.S, C.W, C.H, Fg };

	// Dim the paused world; the HUD stays visible underneath.
	DlgRect(C, 0.0f, 0.0f, W, H, FLinearColor(0.012f, 0.016f, 0.026f, 0.62f));
	DlgGrad(C, 0.0f, 0.0f, W * 0.58f, H, FLinearColor(0.010f, 0.014f, 0.022f, 0.86f), BlackA(0.0f), false, 0.0f);
	DlgGrad(C, 0.0f, H * 0.62f, W, H * 0.38f, BlackA(0.0f), BlackA(0.45f), true, 0.0f);

	// Panel on the left, anchored like the reference main menu.
	const float PanelW = 568.0f * S;
	const float PanelH = 604.0f * S;
	const float PX = 46.0f * S;
	const float PY = (H - PanelH) * 0.5f;

	DlgShadow(C, PX, PY, PanelW, PanelH, 22.0f * S, 30.0f * S, 0.60f);
	DlgRound(C, PX, PY, PanelW, PanelH, 22.0f * S, FLinearColor(0.040f, 0.045f, 0.056f, 0.92f), WhiteA(0.10f), 1.0f);
	DlgGrad(C, PX + 1.0f, PY + 1.0f, PanelW - 2.0f, 124.0f * S, WhiteA(0.05f), WhiteA(0.0f), true, 21.0f * S);

	// Logo
	DrawLogo(F, PX + 36.0f * S, PY + 30.0f * S, 58.0f * S, true);

	// Profile row (right of the logo area)
	{
		const FString ProfileName = GetProfileName();
		const float Pw = DlgTextW(ProfileName, 16.0f * S, true);
		const float Y = PY + 92.0f * S;
		const float PXr = PX + PanelW - 38.0f * S;
		DlgRound(F, PXr - Pw - 44.0f * S, Y - 15.0f * S, Pw + 44.0f * S, 30.0f * S, 15.0f * S, FLinearColor(0.07f, 0.08f, 0.10f, 0.78f), WhiteA(0.10f), 1.0f);
		DlgIcon(F, PXr - Pw - 26.0f * S, Y, 16.0f * S, TEXT("user"), ExoUI::ColTextDim, 1.6f * S);
		DlgTextMid(F, PXr - 10.0f * S, Y, 16.0f * S, ProfileName, ExoUI::ColText, true, 1.0f);
	}

	// Subtitle with the pause state
	const UWorld* World = U->GetWorld();
	const ENetMode NetMode = World ? World->GetNetMode() : NM_Standalone;
	const bool bLanHost = NetMode == NM_ListenServer;
	const FString PauseTag = bLanHost
		? LocalizedKey(TEXT("ПАУЗА · МИР ОТКРЫТ ДЛЯ СЕТИ"), TEXT("PAUSED · WORLD OPEN TO LAN"))
		: LocalizedKey(TEXT("ПАУЗА"), TEXT("PAUSED"));
	DlgTextMid(F, PX + 38.0f * S, PY + 128.0f * S, 17.0f * S, ExoUI::Ellipsize(PauseTag, 17.0f * S, true, PanelW - 76.0f * S), bLanHost ? ExoUI::ColAccentHi : ExoUI::ColAccent, true);
	DlgRect(F, PX + 36.0f * S, PY + 150.0f * S, PanelW - 72.0f * S, 1.0f, WhiteA(0.08f));

	// Buttons
	const float BtnX = PX + 36.0f * S;
	const float BtnW = PanelW - 72.0f * S;
	const float BtnH = 52.0f * S;
	const float Gap = 10.0f * S;
	const float StartY = PY + 166.0f * S;
	struct FPauseBtn { const TCHAR* Icon; FString Label; bool bPrimary; };
	const FPauseBtn Btns[5] = {
		{ TEXT("play"), LocalizedKey(TEXT("Продолжить"), TEXT("Resume")), true },
		{ TEXT("gear"), LocalizedKey(TEXT("Настройки"), TEXT("Settings")), false },
		{ TEXT("user"), LocalizedKey(TEXT("Персонаж"), TEXT("Character")), false },
		{ TEXT("save"), LocalizedKey(TEXT("Сохранить и выйти в меню"), TEXT("Save & quit to menu")), false },
		{ TEXT("exit"), LocalizedKey(TEXT("Выход"), TEXT("Exit")), false },
	};
	for (int32 i = 0; i < 5; ++i)
	{
		const float Y = StartY + i * (BtnH + Gap);
		const bool bHover = IsHover(BtnX, Y, BtnW, BtnH);
		DrawMenuButton(F, BtnX, Y, BtnW, BtnH, Btns[i].Icon, Btns[i].Label, Btns[i].bPrimary, true, bHover, 19.0f * S);
		AddHit(BtnX, Y, BtnW, BtnH, EHit::PauseBtn, i);
	}

	// ---- Stage 5.6: local-world LAN slot (6th row below the 5 standard buttons)
	{
		const float LY = StartY + 5.0f * (BtnH + Gap);
		const float HintX = BtnX + BtnW * 0.5f;
		const float HintY = LY + BtnH + 15.0f * S;
		if (NetMode == NM_Standalone)
		{
			// Local single-player world: offer «Открыть мир для сети» (reloads the same world + slot as a listen server).
			const bool bHover = IsHover(BtnX, LY, BtnW, BtnH);
			DrawMenuButton(F, BtnX, LY, BtnW, BtnH, TEXT("globe"), LocalizedKey(TEXT("Открыть мир для сети"), TEXT("Open world to LAN")), false, true, bHover, 19.0f * S);
			AddHit(BtnX, LY, BtnW, BtnH, EHit::PauseBtn, 5);
			DlgTextMid(F, HintX, HintY, 14.0f * S,
				ExoUI::Ellipsize(LocalizedKey(TEXT("Друзья подключатся по вашему IP:7777 (LAN / Radmin VPN)"), TEXT("Friends join via your IP:7777 (LAN / Radmin VPN)")), 14.0f * S, false, BtnW),
				ExoUI::ColTextFaint, false, 0.5f);
		}
		else if (bLanHost)
		{
			// Listen host: show the status pill with the address friends should type («Мир открыт для сети · <ip>:<port>»),
			// no button (already open).
			const FString Addr = U->GetLanHostAddress();
			const FString Pill = LocStr(TEXT("Мир открыт для сети · %s"), TEXT("World is open to LAN · %s"), Addr);
			DlgRound(F, BtnX, LY, BtnW, BtnH, 12.0f * S, MulA(ExoUI::ColAccent, 0.14f), MulA(ExoUI::ColAccentLine, 0.60f), 1.0f);
			DlgCircle(F, BtnX + 24.0f * S, LY + BtnH * 0.5f, 9.0f * S, MulA(ExoUI::ColAccent, 0.22f));
			DlgCircle(F, BtnX + 24.0f * S, LY + BtnH * 0.5f, 4.5f * S, ExoUI::ColAccent);
			DlgTextMid(F, BtnX + 44.0f * S, LY + BtnH * 0.5f, 17.0f * S, ExoUI::Ellipsize(Pill, 17.0f * S, true, BtnW - 58.0f * S), ExoUI::ColText, true);
			DlgTextMid(F, HintX, HintY, 14.0f * S,
				ExoUI::Ellipsize(LocalizedKey(TEXT("Друзья вводят этот адрес в «Сетевая игра» · «Подключиться»"), TEXT("Friends enter this address in \"Multiplayer\" · \"Connect\"")), 14.0f * S, false, BtnW),
				ExoUI::ColTextFaint, false, 0.5f);
		}
		else
		{
			// Client / dedicated: the session is owned by the host.
			DlgTextMid(F, HintX, HintY, 14.0f * S,
				ExoUI::Ellipsize(LocalizedKey(TEXT("Вы подключены к серверу · сессией управляет хост"), TEXT("Connected to a server · the host manages the session")), 14.0f * S, false, BtnW),
				ExoUI::ColTextFaint, false, 0.5f);
		}
	}

	// World info line at the bottom of the panel
	{
		AExoWorldManager* Manager = U->GetWorldManager();
		const FString SlotStr = Manager ? Manager->GetSaveSlot() : FString(TEXT("—"));
		const FString Info = Manager
			? FString::Printf(TEXT("%s: %s  ·  %s %u"), *LocalizedKey(TEXT("Мир"), TEXT("World")), *SlotStr, *LocalizedKey(TEXT("сид"), TEXT("seed")), Manager->GetWorldSeed())
			: FString(TEXT("—"));
		DlgTextMid(F, PX + 38.0f * S, PY + PanelH - 32.0f * S, 15.0f * S, ExoUI::Ellipsize(Info, 15.0f * S, false, PanelW - 76.0f * S), ExoUI::ColTextFaint);
	}
}

// ============================================================================ factory

namespace ExoUI
{
	TSharedRef<SWidget> CreateMainMenuWidget(UExoUISubsystem* UISubsystem)
	{
		return SNew(SExoMainMenu, UISubsystem);
	}
}
