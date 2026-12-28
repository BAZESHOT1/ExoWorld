#include "Character/ExoHUD.h"

#include "Camera/CameraComponent.h"
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoWorldSettings.h"
#include "DrawDebugHelpers.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/World.h"
#include "GameFramework/PlayerState.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Geology/ExoMaterialTypes.h"
#include "Mining/ExoMiningTools.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Vegetation/ExoVegetationSubsystem.h"
#include "Vegetation/ExoWindSubsystem.h"
#include "UI/ExoUISubsystem.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterTypes.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

namespace
{
	const FLinearColor ColPanel(0.012f, 0.016f, 0.024f, 0.74f);
	const FLinearColor ColPanelSolid(0.014f, 0.020f, 0.030f, 0.94f);
	const FLinearColor ColPanelDarker(0.008f, 0.010f, 0.016f, 0.86f);
	const FLinearColor ColBorder(0.86f, 0.62f, 0.28f, 0.55f);
	const FLinearColor ColText(0.93f, 0.95f, 0.97f, 1.0f);
	const FLinearColor ColTextDim(0.64f, 0.70f, 0.77f, 1.0f);
	const FLinearColor ColAmber(1.0f, 0.72f, 0.30f, 1.0f);
	const FLinearColor ColGreen(0.42f, 0.95f, 0.52f, 1.0f);
	const FLinearColor ColRed(1.0f, 0.38f, 0.30f, 1.0f);
	const FLinearColor ColCyan(0.45f, 0.85f, 1.0f, 1.0f);
	const FLinearColor ColShadow(0.0f, 0.0f, 0.0f, 0.72f);

	FORCEINLINE FLinearColor FromFColor(const FColor& C, float Alpha = 1.0f)
	{
		return FLinearColor(C.R / 255.0f, C.G / 255.0f, C.B / 255.0f, Alpha);
	}
}

AExoHUD::AExoHUD()
{
	PrimaryActorTick.bCanEverTick = false;
}

void AExoHUD::RefreshCachedRefs()
{
	ExoPC = Cast<AExoPlayerController>(GetOwningPlayerController());
	ExoChar = ExoPC ? Cast<AExoPlayerCharacter>(ExoPC->GetPawn()) : nullptr;
	UWorld* World = GetWorld();
	Subsystem = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	Manager = World ? AExoWorldManager::Find(World) : nullptr;
	Veg = World ? World->GetSubsystem<UVegetationSubsystem>() : nullptr;
	Water = World ? World->GetSubsystem<UExoWaterSubsystem>() : nullptr;
}

// ============================================================================ primitives

void AExoHUD::DrawShadowedText(const FString& Text, float X, float Y, UFont* Font, float Scale, const FLinearColor& Color, bool bCenterX, bool bShadow)
{
	if (Text.IsEmpty() || !Canvas)
	{
		return;
	}
	if (!Font)
	{
		Font = GEngine->GetMediumFont();
	}

	float DrawX = X;
	if (bCenterX)
	{
		DrawX = X - MeasureTextWidth(Text, Font, Scale) * 0.5f;
	}

	if (bShadow)
	{
		const float Offset = FMath::Max(1.0f, FMath::RoundToFloat(1.5f * UIScale));
		DrawText(Text, ColShadow, DrawX + Offset, Y + Offset, Font, Scale, false);
	}
	DrawText(Text, Color, DrawX, Y, Font, Scale, false);
}

void AExoHUD::DrawScreenLine(float X0, float Y0, float X1, float Y1, const FLinearColor& Color, float Thickness)
{
	DrawLine(X0, Y0, X1, Y1, Color, Thickness);
}

void AExoHUD::DrawPanel(float X, float Y, float W, float H, const FLinearColor& Fill, const FLinearColor& Border, float BorderThickness)
{
	DrawRect(Fill, X, Y, W, H);
	if (Border.A > 0.001f)
	{
		const float T = FMath::Max(1.0f, BorderThickness);
		DrawRect(Border, X, Y, W, T);
		DrawRect(Border, X, Y + H - T, W, T);
		DrawRect(Border, X, Y, T, H);
		DrawRect(Border, X + W - T, Y, T, H);
	}
}

float AExoHUD::MeasureTextWidth(const FString& Text, UFont* Font, float Scale)
{
	float W = 0.0f;
	float H = 0.0f;
	GetTextSize(Text, W, H, Font ? Font : GEngine->GetMediumFont(), Scale);
	return W;
}

float AExoHUD::MeasureTextHeight(const FString& Text, UFont* Font, float Scale)
{
	float W = 0.0f;
	float H = 0.0f;
	GetTextSize(Text.IsEmpty() ? FString(TEXT("Ag")) : Text, W, H, Font ? Font : GEngine->GetMediumFont(), Scale);
	return H;
}

void AExoHUD::WrapLines(const FString& Text, UFont* Font, float Scale, float MaxWidth, TArray<FString>& OutLines)
{
	// The help/hint strings are pipe separated; wrap on '|' boundaries when a line is too wide, otherwise on spaces.
	TArray<FString> Segments;
	Text.ParseIntoArray(Segments, TEXT("|"), true);
	FString Current;
	for (const FString& Raw : Segments)
	{
		const FString Segment = Raw.TrimStartAndEnd();
		if (Segment.IsEmpty())
		{
			continue;
		}
		const FString Candidate = Current.IsEmpty() ? Segment : (Current + TEXT("  |  ") + Segment);
		if (!Current.IsEmpty() && MeasureTextWidth(Candidate, Font, Scale) > MaxWidth)
		{
			OutLines.Add(Current);
			Current = Segment;
		}
		else
		{
			Current = Candidate;
		}
	}
	if (!Current.IsEmpty())
	{
		// Hard-wrap a single over-long segment on spaces.
		if (MeasureTextWidth(Current, Font, Scale) <= MaxWidth)
		{
			OutLines.Add(Current);
		}
		else
		{
			TArray<FString> Words;
			Current.ParseIntoArray(Words, TEXT(" "), true);
			FString Line;
			for (const FString& Word : Words)
			{
				const FString Try = Line.IsEmpty() ? Word : (Line + TEXT(" ") + Word);
				if (!Line.IsEmpty() && MeasureTextWidth(Try, Font, Scale) > MaxWidth)
				{
					OutLines.Add(Line);
					Line = Word;
				}
				else
				{
					Line = Try;
				}
			}
			if (!Line.IsEmpty())
			{
				OutLines.Add(Line);
			}
		}
	}
}

float AExoHUD::DrawWrappedText(const FString& Text, float X, float Y, float MaxWidth, UFont* Font, float Scale, const FLinearColor& Color, float LineSpacing)
{
	TArray<FString> Lines;
	WrapLines(Text, Font, Scale, MaxWidth, Lines);
	const float LineH = MeasureTextHeight(TEXT("Ag"), Font, Scale) + LineSpacing;
	float CursorY = Y;
	for (const FString& Line : Lines)
	{
		DrawShadowedText(Line, X, CursorY, Font, Scale, Color);
		CursorY += LineH;
	}
	return CursorY - Y;
}

bool AExoHUD::ProjectToScreen(const FVector& WorldLocation, FVector2D& OutScreen) const
{
	return ExoPC && ExoPC->ProjectWorldLocationToScreen(WorldLocation, OutScreen, false);
}

void AExoHUD::DrawWorldLabel(const FVector& WorldLocation, const FString& Text, UFont* Font, float Scale, const FLinearColor& Color)
{
	FVector2D Screen;
	if (!ProjectToScreen(WorldLocation, Screen) || !Canvas)
	{
		return;
	}
	const float W = static_cast<float>(Canvas->SizeX);
	const float H = static_cast<float>(Canvas->SizeY);
	if (Screen.X < -80.0f || Screen.Y < -24.0f || Screen.X > W + 80.0f || Screen.Y > H + 24.0f)
	{
		return;
	}
	DrawShadowedText(Text, static_cast<float>(Screen.X), static_cast<float>(Screen.Y), Font, Scale, Color, true);
}

float AExoHUD::GetVerticalUpComponent(const FVector& V)
{
	// World is Z-up (Unreal convention): terrain height is the Z component.
	return static_cast<float>(V.Z);
}

FVector AExoHUD::GetBoxLabelPoint(const FBox& Bounds)
{
	// Top-centre of a chunk box lifted slightly so the label floats above the bounds (Z is up).
	const FVector Center = Bounds.GetCenter();
	return FVector(Center.X, Center.Y, Bounds.Max.Z + 35.0);
}

FColor AExoHUD::GetLODColor(int32 LOD)
{
	switch (LOD)
	{
	case 0: return FColor(70, 235, 95);
	case 1: return FColor(245, 225, 70);
	case 2: return FColor(255, 150, 45);
	case 3: return FColor(255, 70, 60);
	default: return FColor(140, 140, 140);
	}
}

// ============================================================================ DrawHUD

void AExoHUD::DrawHUD()
{
	Super::DrawHUD();

	// Stage 4 UI: once the world is running, the Slate HUD (UExoUISubsystem + SExoHud) replaces this legacy canvas
	// HUD (info panel, crosshair, help, Generating banner, menu). Only the F3 debug overlay and F4 debug views
	// keep drawing here while debug is requested.
	if (const UWorld* UIWorld = GetWorld())
	{
		if (const UExoUISubsystem* UISubsystem = UIWorld->GetSubsystem<UExoUISubsystem>())
		{
			if (UISubsystem->GetState() != EExoUIState::Boot)
			{
				const AExoPlayerController* LocalPC = Cast<AExoPlayerController>(UIWorld->GetFirstPlayerController());
				if (LocalPC && !LocalPC->IsDebugVisible() && LocalPC->GetDebugView() == EExoDebugView::Off)
				{
					return;
				}
			}
		}
	}

	RefreshCachedRefs();

	if (!Canvas || !ExoPC)
	{
		return;
	}

	const float ScreenH = static_cast<float>(Canvas->SizeY);
	UIScale = FMath::Clamp(ScreenH / 1080.0f, 0.7f, 1.75f);

	const UWorld* World = GetWorld();
	const float Dt = World ? FMath::Clamp(World->GetDeltaSeconds(), 0.0005f, 0.25f) : (1.0f / 60.0f);
	const float InstantFPS = 1.0f / Dt;
	SmoothedFPS = (SmoothedFPS <= 0.0f) ? InstantFPS : FMath::Lerp(SmoothedFPS, InstantFPS, FMath::Clamp(Dt * 3.0f, 0.0f, 1.0f));
	AnimTime = World ? World->GetRealTimeSeconds() : (AnimTime + Dt);

	// The pause/menu overlay replaces the HUD and stays visible even when the HUD was hidden with F1.
	if (ExoPC->IsMenuOpen())
	{
		DrawMenu();
		return;
	}

	// F1: hide everything (crosshair, panels, debug overlay, toast).
	if (ExoPC->IsHudHidden())
	{
		return;
	}

	DrawCrosshairAndMining();
	DrawGeneratingBanner();
	DrawInfoPanel();
	DrawHelpPanel();
	DrawToast();

	if (ExoPC->IsDebugVisible() && Subsystem && ExoChar)
	{
		DrawDebugOverlay();
	}
}

// ============================================================================ crosshair & mining bar

void AExoHUD::DrawCrosshairAndMining()
{
	const float CX = static_cast<float>(Canvas->SizeX) * 0.5f;
	const float CY = static_cast<float>(Canvas->SizeY) * 0.5f;
	const float S = UIScale;

	const bool bAxeMode = ExoChar && ExoChar->IsAxeMode();
	const FExoAxeTarget AxeTarget = ExoChar ? ExoChar->GetAxeTarget() : FExoAxeTarget();
	const bool bAxeHit = bAxeMode && AxeTarget.bHit;
	const float AxeHealthFrac = bAxeHit && AxeTarget.MaxHealth > 0.0f ? FMath::Clamp(AxeTarget.Health / AxeTarget.MaxHealth, 0.0f, 1.0f) : 1.0f;

	const bool bHasTarget = !bAxeMode && ExoChar && ExoChar->HasMiningTarget();
	const bool bMineable = !bAxeMode && ExoChar && ExoChar->IsTargetMineable();
	const bool bReady = !bAxeMode && ExoChar && ExoChar->IsMiningReady();
	const bool bHeld = !bAxeMode && ExoChar && ExoChar->IsMiningHeld();
	const float Progress = ExoChar ? ExoChar->GetMiningProgress() : 0.0f;

	FLinearColor Color(0.95f, 0.97f, 1.0f, 0.92f);
	if (bAxeMode)
	{
		if (bAxeHit)
		{
			// Gold on any tree / shrub in reach, shifting to red as its health gets low.
			Color = FMath::Lerp(ColRed, ColAmber, FMath::Clamp((AxeHealthFrac - 0.15f) / 0.45f, 0.0f, 1.0f));
		}
	}
	else if (bReady)
	{
		Color = ColGreen;
	}
	else if (bMineable && Progress > 0.001f)
	{
		Color = FMath::Lerp(ColAmber, ColRed, FMath::Clamp(Progress, 0.0f, 1.0f));
	}
	else if (bMineable)
	{
		Color = ColAmber;
	}
	else if (bHasTarget)
	{
		Color = ColTextDim;
	}

	const float Gap = 6.0f * S;
	const float Len = 9.0f * S;
	const float Thick = FMath::Max(1.6f, 2.0f * S);
	const FLinearColor CrossShadow(0.0f, 0.0f, 0.0f, 0.55f);

	auto CrossLine = [this, &CrossShadow, Thick, S](float X0, float Y0, float X1, float Y1, const FLinearColor& LineColor)
	{
		const float Off = FMath::Max(1.0f, 1.4f * S);
		DrawLine(X0 + Off, Y0 + Off, X1 + Off, Y1 + Off, CrossShadow, Thick + 1.5f);
		DrawLine(X0, Y0, X1, Y1, LineColor, Thick);
	};

	CrossLine(CX - Gap - Len, CY, CX - Gap, CY, Color);
	CrossLine(CX + Gap, CY, CX + Gap + Len, CY, Color);
	CrossLine(CX, CY - Gap - Len, CX, CY - Gap, Color);
	CrossLine(CX, CY + Gap, CX, CY + Gap + Len, Color);

	// Centre dot with a shadow.
	DrawRect(CrossShadow, CX - 2.0f * S, CY - 2.0f * S, 4.0f * S + 1.5f, 4.0f * S + 1.5f);
	DrawRect(Color, CX - 1.5f * S, CY - 1.5f * S, 3.0f * S, 3.0f * S);

	// ------------------------------------------------------------------ axe mode: target name + HP bar
	if (bAxeMode)
	{
		if (bAxeHit && ExoChar)
		{
			const EVegetationSpecies SpeciesEnum = static_cast<EVegetationSpecies>(FMath::Clamp(static_cast<int32>(AxeTarget.Species), 0, static_cast<int32>(EVegetationSpecies::Count) - 1));
			const bool bTree = AxeTarget.Kind == EVegetationKind::Tree;
			const float BarW = 170.0f * S;
			const float BarH = 7.0f * S;
			const float BarX = CX - BarW * 0.5f;
			const float BarY = CY + 46.0f * S;

			const FString Label = FString::Printf(TEXT("%s  -  %.0f / %.0f HP"), *FExoVegetationSpeciesRegistry::GetDisplayName(SpeciesEnum), FMath::Max(0.0f, AxeTarget.Health), AxeTarget.MaxHealth);
			DrawShadowedText(Label, CX, BarY - 23.0f * S, GEngine->GetSmallFont(), 1.05f * S, Color, true);

			DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.55f), BarX - 2.0f * S, BarY - 2.0f * S, BarW + 4.0f * S, BarH + 4.0f * S);
			DrawRect(FLinearColor(0.11f, 0.13f, 0.16f, 0.88f), BarX, BarY, BarW, BarH);

			// Low health turns red; healthy wood stays warm gold/green.
			const FLinearColor FillColor = FMath::Lerp(ColRed, FLinearColor(0.62f, 0.90f, 0.38f, 1.0f), FMath::Clamp(AxeHealthFrac * 1.8f - 0.25f, 0.0f, 1.0f));
			const float FillW = AxeHealthFrac * BarW;
			if (FillW > 0.5f)
			{
				DrawRect(FillColor, BarX, BarY, FillW, BarH);
			}
			for (int32 Tick = 1; Tick <= 3; ++Tick)
			{
				DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.45f), BarX + BarW * (Tick * 0.25f), BarY, FMath::Max(1.0f, S), BarH);
			}

			FString SubLine = FString::Printf(TEXT("%s  |  %.1f m  |  "), bTree ? TEXT("TREE") : TEXT("SHRUB"), AxeTarget.DistanceCm * 0.01f);
			SubLine += ExoChar->IsAxeSwinging() ? TEXT("chopping...") : TEXT("hold LMB to chop");
			DrawShadowedText(SubLine, CX, BarY + BarH + 4.0f * S, GEngine->GetSmallFont(), 0.92f * S, ColTextDim, true);
		}
		else if (ExoChar)
		{
			DrawShadowedText(TEXT("AXE  -  no tree or shrub in reach"), CX, CY + 46.0f * S, GEngine->GetSmallFont(), 0.92f * S, ColTextDim, true);
		}
		return;
	}

	// Mining progress bar under the crosshair while a mineable target is being charged.
	if (bMineable && (bHeld || Progress > 0.001f))
	{
		const float BarW = 150.0f * S;
		const float BarH = 7.0f * S;
		const float BarX = CX - BarW * 0.5f;
		const float BarY = CY + 46.0f * S;

		DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.55f), BarX - 2.0f * S, BarY - 2.0f * S, BarW + 4.0f * S, BarH + 4.0f * S);
		DrawRect(FLinearColor(0.11f, 0.13f, 0.16f, 0.88f), BarX, BarY, BarW, BarH);

		const FLinearColor FillColor = bReady ? ColGreen : FMath::Lerp(ColAmber, ColRed, FMath::Clamp(Progress, 0.0f, 1.0f));
		const float FillW = FMath::Clamp(Progress, 0.0f, 1.0f) * BarW;
		if (FillW > 0.5f)
		{
			DrawRect(FillColor, BarX, BarY, FillW, BarH);
		}

		// Small tick marks at 25/50/75 %.
		for (int32 Tick = 1; Tick <= 3; ++Tick)
		{
			DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.55f), BarX + BarW * (Tick * 0.25f), BarY, FMath::Max(1.0f, S), BarH);
		}

		if (bReady)
		{
			DrawShadowedText(TEXT("BREAKING"), CX, BarY + BarH + 4.0f * S, GEngine->GetSmallFont(), 0.95f * S, ColGreen, true);
		}
	}
}

// ============================================================================ "Generating world..." banner

void AExoHUD::DrawGeneratingBanner()
{
	if (!ExoChar || !ExoChar->IsMovementFrozen())
	{
		return;
	}

	UFont* Medium = GEngine->GetMediumFont();
	const float S = UIScale;
	const float CX = static_cast<float>(Canvas->SizeX) * 0.5f;
	const float CY = static_cast<float>(Canvas->SizeY) * 0.5f - 130.0f * S;
	const float Scale = 1.35f * S;
	const float Pulse = 0.72f + 0.28f * FMath::Sin(AnimTime * 4.0f);

	const FString Msg = TEXT("Generating world...");
	const float TW = MeasureTextWidth(Msg, Medium, Scale);
	const float TH = MeasureTextHeight(Msg, Medium, Scale);
	const float PW = TW + 56.0f * S;
	const float PH = TH + 28.0f * S;
	DrawPanel(CX - PW * 0.5f, CY - PH * 0.5f, PW, PH, ColPanelSolid, ColBorder, 1.5f);
	DrawShadowedText(Msg, CX, CY - TH * 0.5f - 1.0f * S, Medium, Scale, FLinearColor(1.0f, 0.78f, 0.38f, Pulse), true);

	const FString Sub = ExoPC->IsWaitingForSync() ? TEXT("Building chunks and syncing world edits") : TEXT("Building nearby terrain chunks");
	DrawShadowedText(Sub, CX, CY + PH * 0.5f + 8.0f * S, GEngine->GetSmallFont(), 1.0f * S, ColTextDim, true);
}

// ============================================================================ info panel

void AExoHUD::DrawInfoPanel()
{
	UFont* Small = GEngine->GetSmallFont();
	UFont* Medium = GEngine->GetMediumFont();
	const float S = UIScale;
	const float BodyScale = 1.0f * S;
	const float HeadScale = 1.05f * S;
	const float Pad = 12.0f * S;
	const float X0 = 18.0f * S;
	const float Y0 = 18.0f * S;

	TArray<FString> Lines;
	TArray<FLinearColor> Colors;
	auto AddLine = [&Lines, &Colors](const FString& Text, const FLinearColor& Color)
	{
		Lines.Add(Text);
		Colors.Add(Color);
	};

	const bool bHasWorld = Subsystem && Subsystem->IsWorldInitialized();
	const FVector Pos = ExoChar ? ExoChar->GetActorLocation() : FVector::ZeroVector;

	// Seed / slot.
	if (Manager)
	{
		AddLine(FString::Printf(TEXT("Seed %u  |  Slot %s"), Manager->GetWorldSeed(), *Manager->GetSaveSlot()), ColText);
	}
	else
	{
		AddLine(TEXT("Seed —  |  Slot —"), ColTextDim);
	}

	// Position, biome, depth relative to the local surface.
	if (bHasWorld)
	{
		// Ask the generator directly with the horizontal world (X, Y) column: Subsystem::SampleSurface
		// currently forwards (X, Z) while the Z-up generator expects (X, Y).
		const FExoSurfaceSample Surface = Subsystem->GetGenerator().SampleSurface(static_cast<float>(Pos.X), static_cast<float>(Pos.Y));
		// Z-up: positive when the pawn is below the local terrain surface.
		const float BelowCm = Surface.HeightCm - GetVerticalUpComponent(Pos);
		const FString DepthText = BelowCm >= 0.0f
			? FString::Printf(TEXT("%.1f m below surface"), BelowCm * 0.01f)
			: FString::Printf(TEXT("%.1f m above surface"), -BelowCm * 0.01f);
		AddLine(FString::Printf(TEXT("Pos %.0f, %.0f, %.0f  |  %s  |  %s"), Pos.X, Pos.Y, Pos.Z, *Surface.Biome.ToString(), *DepthText), ColText);

		const UExoWorldSettings* Settings = UExoWorldSettings::Get();
		const float ExtentCm = FMath::Max(100.0f, static_cast<float>((Settings ? Settings->ChunkCells : 32) * (Settings ? Settings->VoxelSizeCm : 100.0f)));
		const int32 ChunkX = FMath::FloorToInt(static_cast<float>(Pos.X / ExtentCm));
		const int32 ChunkY = FMath::FloorToInt(static_cast<float>(Pos.Y / ExtentCm));
		const int32 ChunkZ = FMath::FloorToInt(static_cast<float>(Pos.Z / ExtentCm));
		const int32 CurrentLOD = Subsystem->GetCurrentLODAtWorldCm(Pos);
		AddLine(FString::Printf(TEXT("Chunk (%d, %d, %d)  |  LOD %d"), ChunkX, ChunkY, ChunkZ, CurrentLOD), ColText);
	}
	else
	{
		AddLine(FString::Printf(TEXT("Pos %.0f, %.0f, %.0f  |  loading world..."), Pos.X, Pos.Y, Pos.Z), ColTextDim);
		AddLine(TEXT("Chunk —  |  LOD —"), ColTextDim);
	}

	// Mode + aim target + tool (axe mode is the Stage 2 default; R toggles to the Stage 1 mining tools).
	if (ExoChar)
	{
		const bool bAxeMode = ExoChar->IsAxeMode();
		AddLine(FString::Printf(TEXT("Mode: %s  |  LMB %s  |  R switch  |  Q tool"), *ExoChar->GetAxeModeName(), bAxeMode ? TEXT("chop") : TEXT("mine")),
			bAxeMode ? ColAmber : ColCyan);

		if (bAxeMode)
		{
			const FExoAxeTarget Target = ExoChar->GetAxeTarget();
			if (Target.bHit)
			{
				const EVegetationSpecies SpeciesEnum = static_cast<EVegetationSpecies>(FMath::Clamp(static_cast<int32>(Target.Species), 0, static_cast<int32>(EVegetationSpecies::Count) - 1));
				const TCHAR* KindText = Target.Kind == EVegetationKind::Tree ? TEXT("tree") : TEXT("shrub");
				const float HealthFrac = Target.MaxHealth > 0.0f ? FMath::Clamp(Target.Health / Target.MaxHealth, 0.0f, 1.0f) : 1.0f;
				FString AimText = FString::Printf(TEXT("Aim %s (%s)  |  hp %.0f/%.0f  |  %.0f cm"),
					*FExoVegetationSpeciesRegistry::GetDisplayName(SpeciesEnum), KindText, FMath::Max(0.0f, Target.Health), Target.MaxHealth, Target.DistanceCm);
				FExoPlantInfo PlantInfo;
				if (Veg && Veg->GetPlantInfo(Target.Id, PlantInfo))
				{
					AimText += FString::Printf(TEXT("  |  cut %u/4"), static_cast<uint32>(PlantInfo.DamageStage));
				}
				AddLine(AimText, HealthFrac <= 0.34f ? ColRed : ColAmber);
			}
			else
			{
				AddLine(FString::Printf(TEXT("Aim (no tree or shrub within %.1f m)"), ExoChar->GetAxeReachCm() * 0.01f), ColTextDim);
			}

			const TCHAR* SwingState = ExoChar->IsAxeSwinging() ? TEXT("swinging") : (ExoChar->GetAxeCooldownProgress() > 0.0f ? TEXT("cooldown") : TEXT("ready"));
			AddLine(FString::Printf(TEXT("Axe  |  reach %.1f m  |  dmg %.0f  |  %s  |  lamp %s"),
				ExoChar->GetAxeReachCm() * 0.01f, ExoChar->GetAxeDamage(), SwingState, ExoChar->IsHeadlampOn() ? TEXT("ON") : TEXT("OFF")), ColText);
		}
		else
		{
			if (ExoChar->HasMiningTarget())
			{
				const EExoMaterial TargetMat = ExoChar->GetMiningTargetMaterial();
				const FExoMaterialDef& Def = FExoMaterialRegistry::Get(TargetMat);
				const float DistanceCm = static_cast<float>(FVector::Dist(ExoChar->GetMiningTargetLocation(), ExoChar->GetCameraLocation()));
				const float Hardness = Def.Physical.Hardness;
				const bool bMineable = ExoChar->IsTargetMineable();
				const float Progress = ExoChar->GetMiningProgress();
				FString AimText;
				if (bMineable)
				{
					AimText = FString::Printf(TEXT("Aim %s  |  hardness %.1f  |  %.0f cm"), *Def.DisplayName, Hardness, DistanceCm);
					if (Progress > 0.001f)
					{
						AimText += FString::Printf(TEXT("  |  charge %.0f%%"), FMath::Clamp(Progress, 0.0f, 1.0f) * 100.0f);
					}
				}
				else
				{
					AimText = FString::Printf(TEXT("Aim %s  |  not mineable  |  %.0f cm"), *Def.DisplayName, DistanceCm);
				}
				AddLine(AimText, bMineable ? ColAmber : ColTextDim);
			}
			else
			{
				AddLine(TEXT("Aim (no chunk in range)"), ColTextDim);
			}

			const int32 ToolIndex = ExoChar->GetToolIndex();
			const FExoToolSpec& Tool = FExoMiningTools::Get(ToolIndex);
			AddLine(FString::Printf(TEXT("Tool %d/%d: %s  |  r %.0f cm  |  power x%.2f  |  lamp %s"),
				ToolIndex + 1, FExoMiningTools::NumTools(), *Tool.Name, Tool.RadiusCm, Tool.Power, ExoChar->IsHeadlampOn() ? TEXT("ON") : TEXT("OFF")), ColText);
		}
	}

	// Streaming / simulation statistics.
	if (bHasWorld)
	{
		const FExoWorldStats Stats = Subsystem->GetStats();
		AddLine(FString::Printf(TEXT("Chunks %d/%d ready  |  jobs %d  |  gen %.1f/%.1f ms  |  mesh %.1f/%.1f ms"),
			Stats.ReadyChunks, Stats.LoadedChunks, Stats.PendingJobs, Stats.LastGenMs, Stats.AvgGenMs, Stats.LastMeshMs, Stats.AvgMeshMs), ColText);
		AddLine(FString::Printf(TEXT("Mem %.1f MB  |  frags %d/%d  |  ops %llu  |  seq %u  |  opLog %d"),
			static_cast<double>(Stats.MemoryBytes) / (1024.0 * 1024.0), Stats.ActiveFragments, Stats.FragmentPoolSize,
			static_cast<unsigned long long>(Stats.OpsApplied), Stats.ServerSequence, Stats.OpLogCount), ColText);
	}

	// Network / sync state.
	if (ExoPC->HasAuthority())
	{
		AddLine(FString::Printf(TEXT("Net HOST  |  server seq %u  |  op log %d  |  queued batches %d"),
			Manager ? Manager->GetServerSequence() : 0, Manager ? Manager->GetOpLogCount() : 0, Manager ? Manager->GetPendingNetBatchCount() : 0), ColText);
	}
	else
	{
		const uint32 Frontier = ExoPC->GetLastReceivedSequence();
		const uint32 Target = ExoPC->GetLatestServerSequence();
		if (ExoPC->IsSyncComplete())
		{
			AddLine(FString::Printf(TEXT("Net SYNCED  |  seq %u  |  batches %d  |  rx ops %d  |  server ops %d"),
				Frontier, ExoPC->GetBatchesReceived(), ExoPC->GetOpsReceived(), ExoPC->GetTotalServerOps()), ColGreen);
		}
		else
		{
			AddLine(FString::Printf(TEXT("Net SYNC %u / %u ops  |  batches %d  |  rx ops %d"),
				Frontier, Target, ExoPC->GetBatchesReceived(), ExoPC->GetOpsReceived()), ColAmber);
		}
	}

	// Wind (Stage 2): single world-wide field shared by all vegetation materials.
	if (const UExoWindSubsystem* Wind = GetWorld() ? GetWorld()->GetSubsystem<UExoWindSubsystem>() : nullptr)
	{
		const FExoWindState WindState = Wind->GetWindState();
		AddLine(FString::Printf(TEXT("Wind %.0f deg  |  strength %.2f (eff %.2f)  |  %.1f m/s  |  gust %.2f%s"),
			WindState.DirectionDegrees, WindState.Strength, WindState.EffectiveStrength, WindState.SpeedMetersPerSecond, WindState.Gust,
			Wind->HasOverride() ? TEXT("  [override]") : TEXT("")), ColText);
	}
	else
	{
		AddLine(TEXT("Wind -"), ColTextDim);
	}

	// Vegetation runtime statistics + client vegetation sync.
	if (Veg && Veg->IsWorldInitialized())
	{
		const FExoVegetationStats VS = Veg->GetStats();
		AddLine(FString::Printf(TEXT("Veg trees %d standing, %d damaged, %d felled  |  shrubs %d (removed %d)  |  grass %d inst"),
			VS.TreesStanding, VS.TreesDamaged, VS.TreesFelled, VS.ShrubsPresent, VS.ShrubsRemoved, VS.GrassVisibleInstances), ColText);
		AddLine(FString::Printf(TEXT("Veg modified %d  |  actors %d (falling %d)  |  HISM %d / %d inst  |  density %.2f/%.2f/%.2f"),
			VS.ModifiedPlants, VS.ActiveTreeActors, VS.ActiveFallingActors, VS.HismComponents, VS.VisualInstances, VS.TreeDensityScale, VS.ShrubDensityScale, VS.GrassDensityScale), ColText);
		if (!ExoPC->HasAuthority())
		{
			const bool bVegSynced = ExoPC->IsVegSyncComplete();
			AddLine(FString::Printf(TEXT("VegNet %s  |  veg seq %d / %d  |  batches %d  |  rx events %d"),
				bVegSynced ? TEXT("SYNCED") : TEXT("SYNC"), ExoPC->GetLastReceivedVegSequence(), ExoPC->GetLatestVegSequence(),
				ExoPC->GetVegBatchesReceived(), ExoPC->GetVegEventsReceived()), bVegSynced ? ColGreen : ColAmber);
		}
	}
	else
	{
		AddLine(TEXT("Veg -  (vegetation subsystem not initialized)"), ColTextDim);
	}

	// Water runtime statistics + client water sync (Stage 3).
	if (Water && Water->IsWorldInitialized())
	{
		const FExoWaterStats WS = Water->GetStats();
		const double MassErrorM3 = WS.Mass.ErrorCm3 / 1.0e6;
		AddLine(FString::Printf(TEXT("Water cells %d (%d active, %d regions)  |  barriers %d  |  mass %.1f m3  |  err %.4f m3  |  sim %.2f ms"),
			WS.WaterCells, WS.ActiveCells, WS.ActiveRegions, WS.BarrierCells, WS.Mass.CurrentVolumeCm3 / 1.0e6, MassErrorM3, WS.LastSimMs),
			FMath::Abs(MassErrorM3) < 0.001 ? ColText : ColAmber);
		if (!ExoPC->HasAuthority())
		{
			const bool bWaterSynced = ExoPC->IsWaterSyncComplete();
			AddLine(FString::Printf(TEXT("WaterNet %s  |  water seq %d / %d  |  batches %d  |  rx events %d"),
				bWaterSynced ? TEXT("SYNCED") : TEXT("SYNC"), ExoPC->GetLastReceivedWaterSequence(), ExoPC->GetLatestWaterSequence(),
				ExoPC->GetWaterBatchesReceived(), ExoPC->GetWaterEventsReceived()), bWaterSynced ? ColGreen : ColAmber);
		}
	}
	else
	{
		AddLine(TEXT("Water -  (water subsystem not initialized)"), ColTextDim);
	}

	// Performance / ping / debug view.
	const FString PingText = ExoPC->HasAuthority()
		? FString(TEXT("ping host"))
		: FString::Printf(TEXT("ping %.0f ms  |  jitter %.1f ms"), ExoPC->GetPingSeconds() * 1000.0f, ExoPC->GetJitterSeconds() * 1000.0f);
	AddLine(FString::Printf(TEXT("FPS %.0f  |  %s  |  view %s"), SmoothedFPS, *PingText, *AExoPlayerController::GetDebugViewName(ExoPC->GetDebugView())), ColText);

	// Layout.
	const float HeadH = MeasureTextHeight(TEXT("EXOWORLD"), Medium, HeadScale) + 6.0f * S;
	const float LineH = MeasureTextHeight(TEXT("Ag"), Small, BodyScale) + 4.0f * S;

	float MaxWidth = MeasureTextWidth(TEXT("EXOWORLD — STAGE 2"), Medium, HeadScale);
	for (const FString& Line : Lines)
	{
		MaxWidth = FMath::Max(MaxWidth, MeasureTextWidth(Line, Small, BodyScale));
	}

	const float PanelW = MaxWidth + Pad * 2.0f;
	const float PanelH = Pad * 2.0f + HeadH + LineH * Lines.Num() + 2.0f * S;
	DrawPanel(X0, Y0, PanelW, PanelH, ColPanel, ColBorder, 1.0f);
	DrawRect(ColAmber, X0, Y0, 3.0f * S, PanelH);

	float Y = Y0 + Pad;
	DrawShadowedText(TEXT("EXOWORLD — STAGE 2"), X0 + Pad, Y, Medium, HeadScale, FLinearColor(1.0f, 0.93f, 0.82f, 1.0f));
	Y += HeadH;
	for (int32 i = 0; i < Lines.Num(); ++i)
	{
		DrawShadowedText(Lines[i], X0 + Pad, Y, Small, BodyScale, Colors[i]);
		Y += LineH;
	}
}

// ============================================================================ controls strip

void AExoHUD::DrawHelpPanel()
{
	UFont* Small = GEngine->GetSmallFont();
	const float S = UIScale;
	const float Scale = 0.98f * S;
	const float Pad = 9.0f * S;
	const float LineH = MeasureTextHeight(TEXT("Ag"), Small, Scale) + 3.0f * S;

	const FString HelpText = TEXT(
		"WASD move | Space jump | Shift sprint | Ctrl crouch (C toggle) | LMB chop / mine | R axe-mining mode | Q mining tool | F lamp | F1 HUD | F3 debug | F4 view | F5 save | F12 screenshot | Esc menu | ~ console");

	const float MaxTextWidth = FMath::Min(static_cast<float>(Canvas->SizeX) * 0.64f, 1500.0f * S);
	TArray<FString> Lines;
	WrapLines(HelpText, Small, Scale, MaxTextWidth, Lines);
	if (Lines.Num() == 0)
	{
		return;
	}

	float TextW = 0.0f;
	for (const FString& Line : Lines)
	{
		TextW = FMath::Max(TextW, MeasureTextWidth(Line, Small, Scale));
	}
	const float PanelW = TextW + Pad * 2.0f;
	const float PanelH = Pad * 2.0f + LineH * Lines.Num();
	const float X = 18.0f * S;
	const float Y = static_cast<float>(Canvas->SizeY) - 14.0f * S - PanelH;

	DrawPanel(X, Y, PanelW, PanelH, ColPanel, ColBorder, 1.0f);
	float CursorY = Y + Pad;
	for (const FString& Line : Lines)
	{
		DrawShadowedText(Line, X + Pad, CursorY, Small, Scale, ColText);
		CursorY += LineH;
	}
}

// ============================================================================ toast

void AExoHUD::DrawToast()
{
	const FString Toast = ExoPC->GetToastText();
	const float Remaining = ExoPC->GetToastTimeRemaining();
	if (Toast.IsEmpty() || Remaining <= 0.0f)
	{
		return;
	}

	UFont* Medium = GEngine->GetMediumFont();
	const float S = UIScale;
	const float Scale = 1.12f * S;
	const float Alpha = FMath::Clamp(Remaining / 0.45f, 0.0f, 1.0f);
	const float TW = MeasureTextWidth(Toast, Medium, Scale);
	const float TH = MeasureTextHeight(Toast, Medium, Scale);
	const float CX = static_cast<float>(Canvas->SizeX) * 0.5f;
	const float CY = static_cast<float>(Canvas->SizeY) - 136.0f * S;
	const float PW = TW + 40.0f * S;
	const float PH = TH + 18.0f * S;

	DrawPanel(CX - PW * 0.5f, CY - PH * 0.5f, PW, PH, FLinearColor(0.010f, 0.014f, 0.020f, 0.80f * Alpha), FLinearColor(0.86f, 0.62f, 0.28f, 0.60f * Alpha), 1.0f);
	DrawShadowedText(Toast, CX, CY - TH * 0.5f - 1.0f * S, Medium, Scale, FLinearColor(1.0f, 0.95f, 0.86f, Alpha), true);
}

// ============================================================================ pause / menu overlay

void AExoHUD::DrawMenu()
{
	const float ScreenW = static_cast<float>(Canvas->SizeX);
	const float ScreenH = static_cast<float>(Canvas->SizeY);
	const float S = UIScale;
	UFont* Large = GEngine->GetLargeFont();
	UFont* Medium = GEngine->GetMediumFont();
	UFont* Small = GEngine->GetSmallFont();

	// Dim the whole frame.
	DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.68f), 0.0f, 0.0f, ScreenW, ScreenH);

	const float PanelW = FMath::Min(ScreenW - 48.0f * S, 840.0f * S);
	const float PanelH = FMath::Min(ScreenH - 48.0f * S, 690.0f * S);
	const float PX = (ScreenW - PanelW) * 0.5f;
	const float PY = (ScreenH - PanelH) * 0.5f;
	const float CX = ScreenW * 0.5f;

	DrawPanel(PX, PY, PanelW, PanelH, ColPanelSolid, ColBorder, 2.0f);
	DrawRect(ColAmber, PX, PY, PanelW, 3.0f * S);

	float Y = PY + 22.0f * S;

	// Title block.
	const float TitleScale = 2.3f * S;
	const float TitleH = MeasureTextHeight(TEXT("EXOWORLD"), Large, TitleScale);
	DrawShadowedText(TEXT("EXOWORLD"), CX, Y, Large, TitleScale, FLinearColor(1.0f, 0.97f, 0.92f, 1.0f), true);
	Y += TitleH + 8.0f * S;

	const float SubScale = 1.25f * S;
	const float SubH = MeasureTextHeight(TEXT("PAUSED / MENU"), Medium, SubScale);
	DrawShadowedText(TEXT("PAUSED  /  MENU"), CX, Y, Medium, SubScale, ColAmber, true);
	Y += SubH + 6.0f * S;

	const FString InfoLine = FString::Printf(TEXT("Seed %u  |  Slot %s  |  %s"),
		Manager ? Manager->GetWorldSeed() : 0u,
		Manager ? *Manager->GetSaveSlot() : TEXT("—"),
		ExoPC->HasAuthority() ? TEXT("HOST") : TEXT("CLIENT"));
	const float InfoScale = 0.98f * S;
	const float InfoH = MeasureTextHeight(InfoLine, Small, InfoScale);
	DrawShadowedText(InfoLine, CX, Y, Small, InfoScale, ColTextDim, true);
	Y += InfoH + 12.0f * S;

	// Separator.
	DrawRect(FLinearColor(0.86f, 0.62f, 0.28f, 0.35f), PX + 48.0f * S, Y, PanelW - 96.0f * S, FMath::Max(1.0f, S));
	Y += 14.0f * S;

	// Controls list (two columns).
	struct FControlRow { const TCHAR* Keys; const TCHAR* Action; };
	static const FControlRow Rows[] = {
		{ TEXT("W A S D"), TEXT("Move") },
		{ TEXT("Mouse"), TEXT("Look around") },
		{ TEXT("Space"), TEXT("Jump") },
		{ TEXT("Shift (hold)"), TEXT("Sprint") },
		{ TEXT("Ctrl (hold)  /  C (toggle)"), TEXT("Crouch") },
		{ TEXT("Left mouse (axe mode, hold)"), TEXT("Chop trees & shrubs — each hit cuts a notch") },
		{ TEXT("Left mouse (mining mode, hold)"), TEXT("Mine / charge the selected mining tool") },
		{ TEXT("R"), TEXT("Toggle axe / mining mode (default: axe)") },
		{ TEXT("Q"), TEXT("Cycle mining tool (switches to mining mode)") },
		{ TEXT("F"), TEXT("Toggle headlamp") },
		{ TEXT("F1"), TEXT("Show / hide the HUD") },
		{ TEXT("F3"), TEXT("Toggle debug overlay") },
		{ TEXT("F4"), TEXT("Cycle debug view (bounds, LOD, probes, ...)") },
		{ TEXT("F5"), TEXT("Quick save (host / standalone)") },
		{ TEXT("F12"), TEXT("Screenshot") },
		{ TEXT("Esc"), TEXT("Resume") },
	};
	const int32 NumRows = UE_ARRAY_COUNT(Rows);

	// Shrink the row spacing / font a little on short panels so the list always fits.
	const float BottomReserve = 194.0f * S;
	const float RowsHeight = FMath::Max(120.0f * S, (PY + PanelH - BottomReserve) - Y);
	const float RowH = FMath::Clamp(RowsHeight / static_cast<float>(NumRows), 14.0f * S, 24.0f * S);
	const float RowScale = FMath::Min(1.08f * S, RowH / (18.0f * S) * 1.0f);
	const float KeyX = PX + 64.0f * S;
	const float ActionX = PX + PanelW * 0.42f;

	for (int32 i = 0; i < NumRows; ++i)
	{
		const bool bHighlight = FCString::Stricmp(Rows[i].Keys, TEXT("Esc")) == 0;
		DrawShadowedText(Rows[i].Keys, KeyX, Y, Small, RowScale, bHighlight ? ColAmber : FLinearColor(1.0f, 0.86f, 0.62f, 1.0f));
		DrawShadowedText(Rows[i].Action, ActionX, Y, Small, RowScale, bHighlight ? ColAmber : ColText);
		Y += RowH;
	}

	Y = PY + PanelH - BottomReserve + 4.0f * S;

	// Separator.
	DrawRect(FLinearColor(0.86f, 0.62f, 0.28f, 0.35f), PX + 48.0f * S, Y, PanelW - 96.0f * S, FMath::Max(1.0f, S));
	Y += 12.0f * S;

	// Hints and console commands.
	const float HintScale = 1.0f * S;
	const float HintLineH = MeasureTextHeight(TEXT("Ag"), Small, HintScale) + 4.0f * S;
	DrawShadowedText(TEXT("Esc — resume        F3 — debug overlay        F4 — cycle debug view"), CX, Y, Small, HintScale, ColText, true);
	Y += HintLineH;
	DrawShadowedText(TEXT("~ console:  ExoSeed 123  |  ExoResetWorld 123  |  ExoSave  |  ExoDig 120  |  ExoRaise 220 2  |  ExoTool 2  |  ExoTeleport X Y  |  ExoSetTime 9"), CX, Y, Small, HintScale * 0.94f, ColTextDim, true);
	Y += HintLineH;
	DrawShadowedText(TEXT("~ vegetation:  ExoWind <dir> <strength>  |  ExoVegDensity <tree> <shrub> <grass>  |  ExoFellNearest [yaw]  |  ExoVegInfo  |  ExoDebugView 8"), CX, Y, Small, HintScale * 0.94f, ColTextDim, true);
	Y += HintLineH;
	DrawShadowedText(TEXT("~ water:  ExoWaterLake  |  ExoWaterRiver  |  ExoWaterWaterfall  |  ExoWaterFill  |  ExoWaterDrain  |  ExoWaterDam  |  ExoWaterUndam  |  ExoWaterBarrier  |  ExoWaterUnbarrier  |  ExoWaterInfo  |  ExoWaterMass  |  ExoDebugView 9"), CX, Y, Small, HintScale * 0.94f, ColTextDim, true);
	Y += HintLineH;
	DrawShadowedText(TEXT("Stage 3 water  -  procedural, destructible SDF voxel world with rivers, lakes, vegetation & interactive water"), CX, Y + 2.0f * S, Small, HintScale * 0.92f, FLinearColor(0.55f, 0.60f, 0.66f, 1.0f), true);
}

// ============================================================================ debug overlay

FVector AExoHUD::ComputeProbePointCm(float MaxDistanceCm) const
{
	if (ExoChar && ExoChar->HasMiningTarget())
	{
		return ExoChar->GetMiningTargetLocation();
	}

	// Use the character camera helpers (camera location + current view forward).
	FVector ViewLocation = FVector::ZeroVector;
	FVector ViewDirection = FVector::ForwardVector;
	if (ExoChar)
	{
		ViewLocation = ExoChar->GetCameraLocation();
		ViewDirection = ExoChar->GetCameraForward();
	}
	else if (ExoPC)
	{
		FRotator ViewRotation = FRotator::ZeroRotator;
		ExoPC->GetPlayerViewPoint(ViewLocation, ViewRotation);
		ViewDirection = ViewRotation.Vector();
	}
	const FVector End = ViewLocation + ViewDirection * MaxDistanceCm;
	FHitResult Hit;
	FCollisionQueryParams Params(FName(TEXT("ExoProbeTrace")), false);
	if (GetWorld() && GetWorld()->LineTraceSingleByObjectType(Hit, ViewLocation, End, FCollisionObjectQueryParams(ECC_WorldStatic), Params))
	{
		return Hit.ImpactPoint + Hit.ImpactNormal * 20.0;
	}
	return End;
}

FColor AExoHUD::GetMaterialProbeColor(EExoMaterial Material, bool& bOutVisible) const
{
	bOutVisible = true;
	if (Material == EExoMaterial::Air || Material == EExoMaterial::Count)
	{
		// Faint blue-grey dots keep the probe grid readable inside caves.
		return FColor(52, 64, 82);
	}
	return FExoMaterialRegistry::GetDebugColor(Material).ToFColor(true);
}

void AExoHUD::DebugChunkBounds(bool bLodColoring)
{
	UWorld* World = GetWorld();
	if (!World || !Subsystem || !ExoChar)
	{
		return;
	}

	const FVector CamLoc = ExoChar->GetCameraLocation();
	TArray<FExoChunkDebugInfo> Chunks;
	Subsystem->CollectLoadedChunks(Chunks);
	Chunks.Sort([&CamLoc](const FExoChunkDebugInfo& A, const FExoChunkDebugInfo& B)
	{
		return FVector::DistSquared(A.Bounds.GetCenter(), CamLoc) < FVector::DistSquared(B.Bounds.GetCenter(), CamLoc);
	});

	UFont* Small = GEngine->GetSmallFont();
	const float LabelScale = 0.9f * UIScale;
	const int32 MaxBoxes = 64;
	const int32 MaxLabels = 22;
	const int32 Count = FMath::Min(Chunks.Num(), MaxBoxes);
	for (int32 i = 0; i < Count; ++i)
	{
		const FExoChunkDebugInfo& Chunk = Chunks[i];
		FColor Color;
		if (bLodColoring)
		{
			Color = GetLODColor(Chunk.LOD);
		}
		else
		{
			// Ready chunks: white; generating chunks: grey.
			Color = Chunk.bReady ? FColor(240, 240, 240) : FColor(120, 120, 120);
		}

		DrawDebugBox(World, Chunk.Bounds.GetCenter(), Chunk.Bounds.GetExtent(), Color, false, -1.0f, 0, bLodColoring ? 2.0f : 1.5f);

		if (i < MaxLabels && Chunk.bReady)
		{
			const FString Label = bLodColoring
				? FString::Printf(TEXT("LOD%d (%d,%d,%d)"), Chunk.LOD, Chunk.Coord.X, Chunk.Coord.Y, Chunk.Coord.Z)
				: FString::Printf(TEXT("(%d,%d,%d) LOD%d"), Chunk.Coord.X, Chunk.Coord.Y, Chunk.Coord.Z, Chunk.LOD);
			DrawWorldLabel(GetBoxLabelPoint(Chunk.Bounds), Label, Small, LabelScale, FromFColor(Color, 0.95f));
		}
	}
}

void AExoHUD::DebugCollision()
{
	UWorld* World = GetWorld();
	if (!World || !Subsystem || !ExoChar)
	{
		return;
	}

	const FVector CamLoc = ExoChar->GetCameraLocation();
	TArray<FExoChunkDebugInfo> Chunks;
	Subsystem->CollectLoadedChunks(Chunks);
	Chunks.Sort([&CamLoc](const FExoChunkDebugInfo& A, const FExoChunkDebugInfo& B)
	{
		return FVector::DistSquared(A.Bounds.GetCenter(), CamLoc) < FVector::DistSquared(B.Bounds.GetCenter(), CamLoc);
	});

	UFont* Small = GEngine->GetSmallFont();
	const float LabelScale = 0.9f * UIScale;
	const FColor CollisionColor(70, 150, 255);
	const FColor NoCollisionColor(90, 95, 105);
	const int32 MaxBoxes = 64;
	const int32 MaxLabels = 20;
	int32 Boxes = 0;
	int32 Labels = 0;

	for (const FExoChunkDebugInfo& Chunk : Chunks)
	{
		if (Boxes >= MaxBoxes)
		{
			break;
		}
		if (!Chunk.bReady)
		{
			continue;
		}
		++Boxes;
		if (Chunk.bHasCollision)
		{
			DrawDebugBox(World, Chunk.Bounds.GetCenter(), Chunk.Bounds.GetExtent(), CollisionColor, false, -1.0f, 0, 2.5f);
			if (Labels < MaxLabels)
			{
				++Labels;
				DrawWorldLabel(GetBoxLabelPoint(Chunk.Bounds), FString::Printf(TEXT("COLLISION (%d,%d,%d)"), Chunk.Coord.X, Chunk.Coord.Y, Chunk.Coord.Z), Small, LabelScale, FromFColor(CollisionColor));
			}
		}
		else
		{
			// Visual only chunks (high LOD): thin grey outline so the gap is obvious.
			DrawDebugBox(World, Chunk.Bounds.GetCenter(), Chunk.Bounds.GetExtent(), NoCollisionColor, false, -1.0f, 0, 1.0f);
		}
	}
}

void AExoHUD::DebugInstability()
{
	UWorld* World = GetWorld();
	if (!World || !Subsystem)
	{
		return;
	}

	const TArray<FExoInstabilityMarker>& Markers = Subsystem->GetInstabilityMarkers();
	UFont* Small = GEngine->GetSmallFont();
	const float LabelScale = 0.92f * UIScale;
	const int32 MaxMarkers = 40;
	const int32 Count = FMath::Min(Markers.Num(), MaxMarkers);

	for (int32 i = 0; i < Count; ++i)
	{
		const FExoInstabilityMarker& Marker = Markers[i];
		const float Stress = FMath::Clamp(Marker.Stress, 0.0f, 1.0f);
		const FLinearColor Linear = FLinearColor::LerpUsingHSV(FLinearColor(0.20f, 1.0f, 0.35f), FLinearColor(1.0f, 0.20f, 0.15f), Stress);
		const FColor Color = Linear.ToFColor(true);
		DrawDebugSphere(World, Marker.LocationCm, FMath::Clamp(Marker.RadiusCm, 25.0f, 900.0f), 12, Color, false, -1.0f, 0, 2.5f);
		DrawWorldLabel(Marker.LocationCm + FVector(0.0, 0.0, Marker.RadiusCm + 30.0), FString::Printf(TEXT("stress %.2f  r %.0f cm"), Stress, Marker.RadiusCm), Small, LabelScale, FromFColor(Color));
	}
}

void AExoHUD::DebugMaterialProbe()
{
	UWorld* World = GetWorld();
	if (!World || !Subsystem)
	{
		return;
	}

	// 5 x 5 x 5 grid of dots at 60 cm spacing centred on the crosshair hit (or 18 m ahead).
	const FVector Probe = ComputeProbePointCm(1800.0f);
	constexpr float Spacing = 60.0f;
	for (int32 dx = -2; dx <= 2; ++dx)
	{
		for (int32 dy = -2; dy <= 2; ++dy)
		{
			for (int32 dz = -2; dz <= 2; ++dz)
			{
				const FVector P = Probe + FVector(dx * Spacing, dy * Spacing, dz * Spacing);
				const EExoMaterial Mat = Subsystem->GetMaterialAtWorldCm(P);
				bool bVisible = false;
				const FColor Color = GetMaterialProbeColor(Mat, bVisible);
				if (bVisible)
				{
					DrawDebugPoint(World, P, 9.0f, Color, false, -1.0f, 0);
				}
			}
		}
	}
}

void AExoHUD::DebugSdfProbe()
{
	UWorld* World = GetWorld();
	if (!World || !Subsystem)
	{
		return;
	}

	// 11 x 11 camera-facing vertical slice through the probe point: cyan = solid (SDF < 0), orange = air (SDF > 0).
	// The slice is spanned by the horizontal right vector and world up (+Z).
	const FVector Probe = ComputeProbePointCm(1800.0f);
	const FVector Forward = ExoChar ? ExoChar->GetCameraForward() : FVector::ForwardVector;
	const FVector Up = FVector::UpVector;
	FVector Right = FVector::CrossProduct(Up, Forward);
	if (!Right.Normalize())
	{
		Right = (ExoChar && ExoChar->GetCamera()) ? ExoChar->GetCamera()->GetRightVector() : FVector::RightVector;
	}

	constexpr float Spacing = 80.0f;
	for (int32 ix = -5; ix <= 5; ++ix)
	{
		for (int32 iy = -5; iy <= 5; ++iy)
		{
			const FVector P = Probe + Right * (ix * Spacing) + Up * (iy * Spacing);
			float SdfCm = 0.0f;
			if (!Subsystem->SampleLoadedSdfCm(P, SdfCm))
			{
				continue;
			}
			const float T = FMath::Clamp(FMath::Abs(SdfCm) / 250.0f, 0.0f, 1.0f);
			FColor Color;
			if (SdfCm <= 0.0f)
			{
				Color = FLinearColor(0.10f, 0.45f + 0.50f * T, 0.60f + 0.40f * T).ToFColor(true);
			}
			else
			{
				Color = FLinearColor(1.0f, 0.55f - 0.30f * T, 0.10f).ToFColor(true);
			}
			DrawDebugPoint(World, P, 10.0f, Color, false, -1.0f, 0);
		}
	}
}

void AExoHUD::DebugOreProbe(TArray<FString>& OutLegendLines)
{
	UWorld* World = GetWorld();
	if (!World || !Subsystem)
	{
		return;
	}

	// 5 x 5 x 5 grid at 80 cm; only ore samples are drawn, coloured by material.
	const FVector Probe = ComputeProbePointCm(1800.0f);
	constexpr float Spacing = 80.0f;
	int32 OreCounts[static_cast<int32>(EExoMaterial::Count)] = { 0 };
	int32 OreTotal = 0;

	for (int32 dx = -2; dx <= 2; ++dx)
	{
		for (int32 dy = -2; dy <= 2; ++dy)
		{
			for (int32 dz = -2; dz <= 2; ++dz)
			{
				const FVector P = Probe + FVector(dx * Spacing, dy * Spacing, dz * Spacing);
				const EExoMaterial Mat = Subsystem->GetMaterialAtWorldCm(P);
				const int32 MatIndex = static_cast<int32>(Mat);
				if (MatIndex > 0 && MatIndex < static_cast<int32>(EExoMaterial::Count) && FExoMaterialRegistry::IsOre(Mat))
				{
					DrawDebugPoint(World, P, 15.0f, FExoMaterialRegistry::GetDebugColor(Mat).ToFColor(true), false, -1.0f, 0);
					++OreCounts[MatIndex];
					++OreTotal;
				}
			}
		}
	}

	OutLegendLines.Add(FString::Printf(TEXT("5x5x5 @ 80 cm around probe: %d ore sample(s)"), OreTotal));
	bool bAny = false;
	for (int32 MatIndex = 1; MatIndex < static_cast<int32>(EExoMaterial::Count); ++MatIndex)
	{
		if (OreCounts[MatIndex] > 0)
		{
			bAny = true;
			const EExoMaterial Mat = static_cast<EExoMaterial>(MatIndex);
			OutLegendLines.Add(FString::Printf(TEXT("  %s  x%d"), *FExoMaterialRegistry::Get(Mat).DisplayName, OreCounts[MatIndex]));
		}
	}
	if (!bAny)
	{
		OutLegendLines.Add(TEXT("  no ore near the probe (try deeper or a different vein)"));
	}
}

void AExoHUD::DrawDebugLegend(float PanelX, float PanelY, float PanelW, const TArray<FString>& ExtraLines)
{
	UFont* Small = GEngine->GetSmallFont();
	UFont* Medium = GEngine->GetMediumFont();
	const float S = UIScale;
	const float Pad = 10.0f * S;
	const float HeadScale = 1.0f * S;
	const float LineScale = 0.92f * S;
	const float HeadH = MeasureTextHeight(TEXT("Ag"), Medium, HeadScale) + 4.0f * S;
	const float LineH = MeasureTextHeight(TEXT("Ag"), Small, LineScale) + 3.0f * S;

	TArray<FString> Wrapped;
	for (const FString& Line : ExtraLines)
	{
		WrapLines(Line, Small, LineScale, PanelW - Pad * 2.0f, Wrapped);
	}

	const float PanelH = Pad * 2.0f + HeadH + LineH * Wrapped.Num();
	DrawPanel(PanelX, PanelY, PanelW, PanelH, ColPanel, ColBorder, 1.0f);

	float Y = PanelY + Pad;
	DrawShadowedText(FString::Printf(TEXT("DEBUG — %s"), *AExoPlayerController::GetDebugViewName(ExoPC->GetDebugView())), PanelX + Pad, Y, Medium, HeadScale, ColAmber);
	Y += HeadH;
	for (const FString& Line : Wrapped)
	{
		DrawShadowedText(Line, PanelX + Pad, Y, Small, LineScale, ColText);
		Y += LineH;
	}
}

void AExoHUD::DrawDebugOverlay()
{
	if (!Subsystem || !Subsystem->IsWorldInitialized() || !ExoPC)
	{
		return;
	}

	const EExoDebugView View = ExoPC->GetDebugView();
	TArray<FString> LegendLines;

	switch (View)
	{
	case EExoDebugView::Off:
		LegendLines.Add(TEXT("No view selected. Press F4 to cycle: Chunk Bounds, LOD, Material Probe, SDF Probe, Collision, Instability, Ore Probe, Vegetation, Water."));
		break;
	case EExoDebugView::ChunkBounds:
		DebugChunkBounds(false);
		LegendLines.Add(TEXT("white = ready chunk | grey = generating") + FString::Printf(TEXT(" | showing nearest %d"), FMath::Min(64, Subsystem->GetLoadedChunkCount())));
		LegendLines.Add(TEXT("label: chunk coord + current LOD"));
		break;
	case EExoDebugView::LOD:
		DebugChunkBounds(true);
		LegendLines.Add(TEXT("green LOD0 | yellow LOD1 | orange LOD2 | red LOD3"));
		LegendLines.Add(TEXT("label: LOD + chunk coord"));
		break;
	case EExoDebugView::Collision:
		DebugCollision();
		LegendLines.Add(TEXT("blue = collision enabled (LOD0 / LOD1 when configured)"));
		LegendLines.Add(TEXT("grey = visual-only chunk (no collision)"));
		break;
	case EExoDebugView::Instability:
		DebugInstability();
		LegendLines.Add(TEXT("sphere = influence radius, colour green -> red = stress"));
		LegendLines.Add(TEXT("markers appear after digs near weak roofs or detached blocks"));
		break;
	case EExoDebugView::MaterialProbe:
	{
		DebugMaterialProbe();
		const FVector Probe = ComputeProbePointCm(1800.0f);
		LegendLines.Add(FString::Printf(TEXT("5x5x5 dots @ 60 cm around (%.0f, %.0f, %.0f)"), Probe.X, Probe.Y, Probe.Z));
		LegendLines.Add(TEXT("dot colour = material at that point | dark blue-grey = air"));
		break;
	}
	case EExoDebugView::SdfProbe:
	{
		DebugSdfProbe();
		LegendLines.Add(TEXT("11x11 camera-facing slice @ 80 cm through the crosshair hit"));
		LegendLines.Add(TEXT("cyan = solid (SDF < 0) | orange = air (SDF > 0) | brighter = deeper"));
		LegendLines.Add(TEXT("grey points (not drawn) = chunk data not loaded"));
		break;
	}
	case EExoDebugView::OreProbe:
		DebugOreProbe(LegendLines);
		LegendLines.Add(TEXT("dots = ore samples only, 5x5x5 grid @ 80 cm"));
		break;
	case EExoDebugView::Vegetation:
		DebugVegetation(LegendLines);
		break;
	case EExoDebugView::Water:
		DebugWater(LegendLines);
		break;
	default:
		break;
	}

	const float S = UIScale;
	const float PanelW = 350.0f * S;
	const float PanelX = static_cast<float>(Canvas->SizeX) - PanelW - 18.0f * S;
	const float PanelY = 18.0f * S;
	DrawDebugLegend(PanelX, PanelY, PanelW, LegendLines);
}

// ============================================================================ vegetation debug view (Stage 2, EExoDebugView::Vegetation)

void AExoHUD::DebugVegetation(TArray<FString>& OutLegendLines)
{
	UWorld* World = GetWorld();
	if (!World || !Veg || !Veg->IsWorldInitialized())
	{
		OutLegendLines.Add(TEXT("vegetation subsystem is not initialized yet (wait for chunks to load)"));
		return;
	}

	constexpr float RadiusCm = 3500.0f;
	constexpr int32 MaxPlants = 80;
	constexpr int32 MaxLabels = 26;

	const FVector CamLoc = ExoChar ? ExoChar->GetCameraLocation() : FVector::ZeroVector;
	TArray<FExoPlantDebugDraw> Plants;
	Veg->CollectDebugPlants(CamLoc, RadiusCm, MaxPlants, Plants);
	// Closest plants first so the (bounded) label budget is spent on what the player is looking at.
	Plants.Sort([&CamLoc](const FExoPlantDebugDraw& A, const FExoPlantDebugDraw& B)
	{
		return FVector::DistSquared(A.Info.BasePositionCm, CamLoc) < FVector::DistSquared(B.Info.BasePositionCm, CamLoc);
	});

	UFont* Small = GEngine->GetSmallFont();
	const float LabelScale = 0.86f * UIScale;

	auto StateColor = [](const FExoPlantInfo& Info) -> FColor
	{
		if (Info.Kind == EVegetationKind::Shrub)
		{
			return FColor(235, 85, 220); // shrubs are always magenta
		}
		switch (Info.State)
		{
		case EVegetationState::Standing: return Info.bUnstable ? FColor(245, 225, 70) : FColor(70, 235, 95);
		case EVegetationState::Unstable: return FColor(245, 225, 70);
		case EVegetationState::Damaged:  return Info.bUnstable ? FColor(250, 190, 55) : FColor(255, 150, 45);
		case EVegetationState::Falling:  return FColor(255, 95, 60);
		case EVegetationState::Felled:   return FColor(120, 150, 210);
		case EVegetationState::Removed:  return FColor(110, 110, 110);
		default: return FColor(200, 200, 200);
		}
	};

	auto StateName = [](const FExoPlantInfo& Info) -> const TCHAR*
	{
		if (Info.bUnstable && Info.State != EVegetationState::Felled && Info.State != EVegetationState::Falling)
		{
			return TEXT("unstable");
		}
		switch (Info.State)
		{
		case EVegetationState::Standing: return TEXT("standing");
		case EVegetationState::Unstable: return TEXT("unstable");
		case EVegetationState::Damaged:  return TEXT("damaged");
		case EVegetationState::Falling:  return TEXT("falling");
		case EVegetationState::Felled:   return TEXT("felled");
		case EVegetationState::Removed:  return TEXT("removed");
		default: return TEXT("?");
		}
	};

	int32 TreesDrawn = 0;
	int32 ShrubsDrawn = 0;
	int32 UnstableCount = 0;
	int32 DamagedCount = 0;
	int32 FelledCount = 0;
	int32 FallingCount = 0;
	int32 SelectedCount = 0;
	int32 LabelsDrawn = 0;

	for (const FExoPlantDebugDraw& Plant : Plants)
	{
		const FExoPlantInfo& Info = Plant.Info;
		if (Info.State == EVegetationState::Removed)
		{
			continue; // removed shrubs no longer exist visually; ignore them in the overlay
		}
		const bool bTree = Info.Kind == EVegetationKind::Tree;
		const bool bFelled = Info.State == EVegetationState::Felled;
		const bool bFalling = Info.State == EVegetationState::Falling;
		const FColor Color = StateColor(Info);
		const float Thickness = Plant.bSelected ? 4.0f : 2.0f;

		// Fall direction: prefer the subsystem's field, fall back to FallYawDegrees.
		FVector FallDir = Plant.FallDirection;
		if (FallDir.SizeSquared2D() < 0.01)
		{
			FallDir = Info.FallDirection;
		}
		if (FallDir.SizeSquared2D() < 0.01)
		{
			FallDir = FRotator(0.0f, Info.FallYawDegrees, 0.0f).Vector();
		}
		FallDir = FVector(FallDir.X, FallDir.Y, 0.0).GetSafeNormal();
		if (FallDir.IsNearlyZero())
		{
			FallDir = FVector::ForwardVector;
		}

		const FVector Base = Info.BasePositionCm;
		const float Height = FMath::Max(Info.HeightCm, 50.0f);
		const float Radius = FMath::Max(Info.TrunkRadiusCm, 5.0f);
		FVector LabelPos = Base + FVector(0.0, 0.0, Height + 40.0);

		if (bTree)
		{
			++TreesDrawn;

			// 1) Trunk line: upright from the base to the top; along the fall direction once felled.
			const FVector TrunkTop = bFelled
				? Base + FallDir * FMath::Min(Height * 0.80f, 1400.0f) + FVector(0.0, 0.0, Radius)
				: Base + FVector(0.0, 0.0, Height);
			DrawDebugLine(World, Base, TrunkTop, Color, false, -1.0f, 0, Thickness);

			// 2) Centre-of-mass marker: cyan cross at base + Z * CenterOfMassHeight (along the trunk when felled).
			const float CoMHeight = FMath::Clamp(Info.CenterOfMassHeightCm, 10.0f, Height);
			const FVector CoM = bFelled ? (Base + FallDir * CoMHeight + FVector(0.0, 0.0, Radius)) : (Base + FVector(0.0, 0.0, CoMHeight));
			const FColor ComColor(90, 235, 255);
			const float Cross = FMath::Clamp(Height * 0.025f, 12.0f, 35.0f);
			DrawDebugLine(World, CoM - FVector(Cross, 0.0, 0.0), CoM + FVector(Cross, 0.0, 0.0), ComColor, false, -1.0f, 0, 2.0f);
			DrawDebugLine(World, CoM - FVector(0.0, Cross, 0.0), CoM + FVector(0.0, Cross, 0.0), ComColor, false, -1.0f, 0, 2.0f);
			DrawDebugLine(World, CoM - FVector(0.0, 0.0, Cross), CoM + FVector(0.0, 0.0, Cross), ComColor, false, -1.0f, 0, 2.0f);

			// 3) Root support / stability marker: circle on the ground at the base, red when unstable.
			const FColor SupportColor = Info.bUnstable ? FColor(255, 80, 60) : FColor(70, 235, 95);
			DrawDebugCircle(World, Base + FVector(0.0, 0.0, 3.0), Radius * 1.25f + 8.0f, 14, SupportColor, false, -1.0f, 0, 2.0f,
				FVector(1.0, 0.0, 0.0), FVector(0.0, 1.0, 0.0), false);

			// 4) Fall direction arrow: felled / falling trees plus unstable (about to tip) trees.
			if (bFelled || bFalling || Info.bUnstable || Info.State == EVegetationState::Unstable)
			{
				const FVector ArrowStart = Base + FVector(0.0, 0.0, 12.0);
				const FVector ArrowEnd = ArrowStart + FallDir * FMath::Clamp(Height * 0.30f, 140.0f, 420.0f);
				DrawDebugDirectionalArrow(World, ArrowStart, ArrowEnd, 26.0f, Color, false, -1.0f, 0, 3.0f);
			}

			LabelPos = bFelled
				? Base + FallDir * FMath::Min(Height * 0.45f, 800.0f) + FVector(0.0, 0.0, 85.0)
				: Base + FVector(0.0, 0.0, FMath::Min(Height, 2400.0f) + 35.0);
		}
		else
		{
			++ShrubsDrawn;
			// Shrub: short vertical stem line + footprint circle at the base (magenta).
			DrawDebugLine(World, Base, Base + FVector(0.0, 0.0, FMath::Max(Height, Radius * 1.5f)), Color, false, -1.0f, 0, Thickness);
			DrawDebugCircle(World, Base + FVector(0.0, 0.0, 3.0), Radius, 12, Color, false, -1.0f, 0, 2.0f,
				FVector(1.0, 0.0, 0.0), FVector(0.0, 1.0, 0.0), false);
		}

		if (Info.bUnstable)
		{
			++UnstableCount;
		}
		if (Info.State == EVegetationState::Damaged)
		{
			++DamagedCount;
		}
		if (bFelled)
		{
			++FelledCount;
		}
		if (bFalling)
		{
			++FallingCount;
		}
		if (Plant.bSelected)
		{
			++SelectedCount;
		}

		// Label: species key + short ID hex + state / health / damage stage.
		if (LabelsDrawn < MaxLabels)
		{
			++LabelsDrawn;
			const EVegetationSpecies SpeciesEnum = static_cast<EVegetationSpecies>(FMath::Clamp(static_cast<int32>(Info.Species), 0, static_cast<int32>(EVegetationSpecies::Count) - 1));
			const uint32 ShortId = static_cast<uint32>(Info.Id & 0xFFFFFFull);
			const FString Label = FString::Printf(TEXT("%s #%06x %s hp %.0f/%.0f s%u%s"),
				*FExoVegetationSpeciesRegistry::GetKey(SpeciesEnum), ShortId, StateName(Info),
				FMath::Max(0.0f, Info.Health), Info.MaxHealth, static_cast<uint32>(Info.DamageStage),
				Info.bUnstable ? TEXT(" !") : TEXT(""));
			DrawWorldLabel(LabelPos, Label, Small, LabelScale, FromFColor(Color, 0.95f));
		}
	}

	const FExoVegetationStats Stats = Veg->GetStats();

	FString Summary = FString::Printf(TEXT("radius %.0f m: %d plant(s) drawn (trees %d, shrubs %d) | labels %d | unstable %d, damaged %d, falling %d, felled %d"),
		RadiusCm * 0.01f, Plants.Num(), TreesDrawn, ShrubsDrawn, LabelsDrawn, UnstableCount, DamagedCount, FallingCount, FelledCount);
	if (SelectedCount > 0)
	{
		Summary += FString::Printf(TEXT(", selected %d"), SelectedCount);
	}
	OutLegendLines.Add(Summary);
	OutLegendLines.Add(TEXT("green = standing | yellow = unstable | orange = damaged | red = falling | slate = felled | magenta = shrub"));
	OutLegendLines.Add(TEXT("line = trunk | cyan cross = centre of mass | base circle = root support (red = unstable) | arrow = fall direction"));
	OutLegendLines.Add(FString::Printf(TEXT("chunks %d | HISM comps %d | visual instances %d (grass %d) | tree actors %d (falling %d) | pending fell %d | modified %d"),
		Stats.LoadedChunks, Stats.HismComponents, Stats.VisualInstances, Stats.GrassVisibleInstances, Stats.ActiveTreeActors, Stats.ActiveFallingActors, Stats.PendingFellEvents, Stats.ModifiedPlants));
	OutLegendLines.Add(FString::Printf(TEXT("trees standing %d, damaged %d, felled %d | shrubs %d (removed %d) | density T%.2f S%.2f G%.2f | veg gen %.1f/%.1f ms"),
		Stats.TreesStanding, Stats.TreesDamaged, Stats.TreesFelled, Stats.ShrubsPresent, Stats.ShrubsRemoved,
		Stats.TreeDensityScale, Stats.ShrubDensityScale, Stats.GrassDensityScale, Stats.LastVegGenMs, Stats.AvgVegGenMs));
	if (!Stats.bInitialized)
	{
		OutLegendLines.Add(TEXT("vegetation statistics report not initialized"));
	}
}

// ============================================================================ water debug view (Stage 3, EExoDebugView::Water)

void AExoHUD::DebugWater(TArray<FString>& OutLegendLines)
{
	UWorld* World = GetWorld();
	if (!World || !Water || !Water->IsWorldInitialized())
	{
		OutLegendLines.Add(TEXT("water subsystem is not initialized yet (wait for chunks to load)"));
		return;
	}

	constexpr float RadiusCm = 7000.0f;
	constexpr int32 MaxCells = 360;
	constexpr int32 MaxArrows = 110;
	constexpr double ChunkExtentCm = 3200.0; // 32 m water/voxel chunk

	FVector Center = FVector::ZeroVector;
	if (ExoChar)
	{
		Center = ExoChar->GetCameraLocation();
	}
	else if (const APawn* Pawn = ExoPC ? ExoPC->GetPawn() : nullptr)
	{
		Center = Pawn->GetActorLocation();
	}

	TArray<FExoWaterDebugDraw> Cells;
	Water->CollectDebugCells(Center, RadiusCm, MaxCells, Cells);

	auto BodyColor = [](uint8 BodyType) -> FLinearColor
	{
		switch (static_cast<EExoWaterBody>(BodyType))
		{
		case EExoWaterBody::Stream:      return FLinearColor(0.30f, 0.86f, 1.00f, 1.0f); // cyan
		case EExoWaterBody::River:       return FLinearColor(0.24f, 0.55f, 1.00f, 1.0f); // blue
		case EExoWaterBody::Lake:        return FLinearColor(0.42f, 0.40f, 1.00f, 1.0f); // indigo
		case EExoWaterBody::Waterfall:   return FLinearColor(0.88f, 0.97f, 1.00f, 1.0f); // white-cyan
		case EExoWaterBody::Underground: return FLinearColor(0.68f, 0.44f, 1.00f, 1.0f); // purple
		case EExoWaterBody::None:
		default:                         return FLinearColor(0.30f, 0.86f, 0.74f, 1.0f); // edited/delta teal
		}
	};

	int32 TypeCounts[6] = { 0, 0, 0, 0, 0, 0 };
	int32 BarrierDrawn = 0;
	int32 ArrowsDrawn = 0;
	float DeepestCm = 0.0f;
	const float HalfExtent = 45.0f;

	for (const FExoWaterDebugDraw& Cell : Cells)
	{
		const uint8 TypeIndex = static_cast<uint8>(FMath::Clamp(static_cast<int32>(Cell.BodyType), 0, 5));
		++TypeCounts[TypeIndex];
		DeepestCm = FMath::Max(DeepestCm, Cell.DepthCm);

		// Shallow water is drawn dimmer, deep water at full saturation (depth 0..5 m mapped 0.5..1.0).
		const float DepthShade = FMath::Clamp(0.50f + Cell.DepthCm / 1000.0f, 0.50f, 1.0f);
		FLinearColor Color = BodyColor(Cell.BodyType);
		Color.R *= DepthShade;
		Color.G *= DepthShade;
		Color.B *= DepthShade;
		const FColor LineColor = Color.ToFColor(true);

		// Water surface square at the cell's free-surface elevation.
		const FVector C = Cell.CenterCm;
		const double Z = Cell.SurfaceZcm;
		const FVector P0(C.X - HalfExtent, C.Y - HalfExtent, Z);
		const FVector P1(C.X + HalfExtent, C.Y - HalfExtent, Z);
		const FVector P2(C.X + HalfExtent, C.Y + HalfExtent, Z);
		const FVector P3(C.X - HalfExtent, C.Y + HalfExtent, Z);
		DrawDebugLine(World, P0, P1, LineColor, false, -1.0f, 0, 1.5f);
		DrawDebugLine(World, P1, P2, LineColor, false, -1.0f, 0, 1.5f);
		DrawDebugLine(World, P2, P3, LineColor, false, -1.0f, 0, 1.5f);
		DrawDebugLine(World, P3, P0, LineColor, false, -1.0f, 0, 1.5f);

		// Velocity arrow (bounded count so dense rivers stay readable).
		const double SpeedCmS = Cell.Velocity.Size();
		if (SpeedCmS > 5.0 && ArrowsDrawn < MaxArrows)
		{
			const FVector Dir = Cell.Velocity / SpeedCmS;
			const double ArrowLen = FMath::Clamp(SpeedCmS * 0.4, 40.0, 220.0);
			const FVector ArrowStart(C.X, C.Y, Z + 5.0);
			const FVector ArrowEnd = ArrowStart + Dir * ArrowLen;
			DrawDebugDirectionalArrow(World, ArrowStart, ArrowEnd, 16.0f, FColor(255, 235, 120), false, -1.0f, 0, 2.0f);
			++ArrowsDrawn;
		}

		// Barrier cells: amber wire cube around the cell.
		if (Cell.bBarrier)
		{
			DrawDebugBox(World, C, FVector(48.0, 48.0, 48.0), FColor(255, 175, 45), false, -1.0f, 0, 3.0f);
			++BarrierDrawn;
		}
	}

	// Active simulation region bounds: green wire box spanning the active 32 m column range
	// (the subsystem reports active column coordinates in X/Y; Z is centred on the viewer).
	FIntVector ActiveMin(0, 0, 0);
	FIntVector ActiveMax(-1, -1, -1);
	Water->GetActiveChunkBounds(ActiveMin, ActiveMax);
	bool bHasActiveBounds = ActiveMin.X <= ActiveMax.X && ActiveMin.Y <= ActiveMax.Y;
	if (bHasActiveBounds)
	{
		const FVector BoxMin(ActiveMin.X * ChunkExtentCm, ActiveMin.Y * ChunkExtentCm, Center.Z - ChunkExtentCm * 0.5);
		const FVector BoxMax((ActiveMax.X + 1) * ChunkExtentCm, (ActiveMax.Y + 1) * ChunkExtentCm, Center.Z + ChunkExtentCm * 0.5);
		// Sanity clamp: ignore implausible bounds instead of drawing a box across the whole world.
		if ((BoxMax - BoxMin).GetMax() <= 400000.0)
		{
			DrawDebugBox(World, (BoxMin + BoxMax) * 0.5, (BoxMax - BoxMin) * 0.5, FColor(70, 235, 95), false, -1.0f, 0, 2.0f);
		}
		else
		{
			bHasActiveBounds = false;
		}
	}

	const FExoWaterStats Stats = Water->GetStats();
	const FColor BarrierColor(255, 175, 45);
	OutLegendLines.Add(FString::Printf(TEXT("radius %.0f m: %d cell(s) drawn | stream %d, river %d, lake %d, waterfall %d, underground %d, edited %d | barriers %d | arrows %d | deepest %.0f cm"),
		RadiusCm * 0.01f, Cells.Num(), TypeCounts[1], TypeCounts[2], TypeCounts[3], TypeCounts[4], TypeCounts[5], TypeCounts[0], BarrierDrawn, ArrowsDrawn, DeepestCm));
	OutLegendLines.Add(TEXT("square = water surface at free-surface Z | cyan stream, blue river, indigo lake, white waterfall, purple underground, teal edited/delta"));
	OutLegendLines.Add(TEXT("brighter = deeper | yellow arrow = flow velocity (length ~ speed) | amber cube (RGB 255,175,45) = barrier cell"));
	OutLegendLines.Add(FString::Printf(TEXT("green box = active region columns [%d..%d, %d..%d] x 32 m chunks%s"),
		ActiveMin.X, ActiveMax.X, ActiveMin.Y, ActiveMax.Y, bHasActiveBounds ? TEXT("") : TEXT(" (none)")));
	OutLegendLines.Add(FString::Printf(TEXT("cells %d (active %d, barriers %d, waterfalls %d) | regions %d | pending events %d | sim %.2f/%.2f ms | mass %.2f m3, err %.4f m3, saved deltas %d"),
		Stats.WaterCells, Stats.ActiveCells, Stats.BarrierCells, Stats.Waterfalls, Stats.ActiveRegions, Stats.PendingEvents, Stats.LastSimMs, Stats.AvgSimMs,
		Stats.Mass.CurrentVolumeCm3 / 1.0e6, Stats.Mass.ErrorCm3 / 1.0e6, Stats.SavedChunkDeltas));
	if (!Stats.bInitialized)
	{
		OutLegendLines.Add(TEXT("water statistics report not initialized"));
	}
}
