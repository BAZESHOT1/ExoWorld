// ExoWorld UI — Stage 5.2 death / respawn point selection screen (Agent UI-BASE).
// Full-viewport modal painted over the (dead) gameplay view while UExoUISubsystem::IsSpawnSelectOpen():
//   dark translucent backdrop + vignette, centred dark-glass panel (~760·S wide):
//   header : drawn skull emblem + «Вы погибли» / "You died" + «Выберите точку возрождения»
//   list   : FExoSpawnOption rows (option 0 «Точка старта» + bases «База #id» with owner / distance); scrollable;
//            the selected row has an orange outline; click selects, double-click respawns
//   footer : big orange «Возродиться» button + keyboard hints (↑/↓ select, Enter respawn) — Esc does nothing here
// The screen stays until the server hides it (Client_HideSpawnSelect → HideSpawnSelect / SetPlayerDead(false)).
// All strings go through EXOLOC(Ru, En); the widget reads the option list live from UExoUISubsystem.
#include "UI/ExoUIWidgets.h"
#include "UI/ExoUISubsystem.h"
#include "UI/ExoUIStyle.h"
#include "UI/ExoLocalization.h"

#include "Character/ExoPlayerController.h"
#include "Character/ExoPlayerCharacter.h"
#include "Construction/ExoBlockRegistry.h"
#include "Core/ExoLog.h"
#include "Stage4/ExoProfileComponent.h"

#include "Widgets/SLeafWidget.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Clipping.h"
#include "Rendering/DrawElements.h"
#include "Engine/World.h"

// Named namespace (not anonymous) so unity builds never collide with the other UI translation units' helpers.
namespace ExoSpawnSelectPrivate
{
	FORCEINLINE FLinearColor WithA(const FLinearColor& C, float Alpha)
	{
		return FLinearColor(C.R, C.G, C.B, C.A * Alpha);
	}

	struct FRect
	{
		float X = 0.f, Y = 0.f, W = 0.f, H = 0.f;
		FRect() {}
		FRect(float InX, float InY, float InW, float InH) : X(InX), Y(InY), W(InW), H(InH) {}
		float R() const { return X + W; }
		float B() const { return Y + H; }
		FVector2D Center() const { return FVector2D(X + W * 0.5f, Y + H * 0.5f); }
		bool Contains(const FVector2D& P) const { return P.X >= X && P.X < X + W && P.Y >= Y && P.Y < Y + H; }
	};

	float DrawTextC(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Text, float SizePx, const FLinearColor& Color, bool bBold = false, float AlignX = 0.0f)
	{
		if (Text.IsEmpty())
		{
			return 0.f;
		}
		const FVector2D M = ExoUI::MeasureText(Text, SizePx, bBold);
		ExoUI::DrawText(Out, Layer, Geo, FVector2D(X, CenterY - static_cast<float>(M.Y) * 0.5f), Text, SizePx, Color, bBold, AlignX, false);
		return static_cast<float>(M.X);
	}

	FString FormatDistance(float Cm)
	{
		const float M = FMath::Max(0.f, Cm) / 100.f;
		if (M >= 1000.f)
		{
			return FString::Printf(TEXT("%s %s"), *FString::Printf(TEXT("%.2f"), M / 1000.f), *EXOLOC("км", "km"));
		}
		return FString::Printf(TEXT("%d %s"), FMath::RoundToInt(M), *EXOLOC("м", "m"));
	}

	struct FSpawnLayout
	{
		float S = 1.f;
		FVector2D Size = FVector2D::ZeroVector;
		FRect Panel;
		FRect ListView;
		FRect RespawnBtn;
		float RowH = 64.f;
		float RowStride = 72.f;
		float MaxScroll = 0.f;
		float Scroll = 0.f;
	};

	class SExoSpawnSelect : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SExoSpawnSelect) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, UExoUISubsystem* InUI)
		{
			UI = InUI;
			SetCanTick(true);
		}

		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(1920.0, 1080.0); }
		virtual bool SupportsKeyboardFocus() const override { return true; }

		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U || !U->IsSpawnSelectOpen())
			{
				bWasOpen = false;
				return;
			}
			if (!bWasOpen)
			{
				bWasOpen = true;
				Scroll = 0.f;
				Selected = 0;
				LastOptionsKey = FString();
			}
			// Reset the selection when the option list changed (e.g. Server_RequestSpawnOptions re-sent a different list).
			const FString Key = MakeOptionsKey(U->GetSpawnOptions());
			if (Key != LastOptionsKey)
			{
				LastOptionsKey = Key;
				Selected = 0;
			}
			Invalidate(EInvalidateWidgetReason::Paint);
		}

		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
			UExoUISubsystem* U = UI.Get();
			if (!U || !U->IsSpawnSelectOpen() || LocalSize.X < 8.f || LocalSize.Y < 8.f)
			{
				return LayerId;
			}
			ExoBlocks::EnsureInit();
			ComputeLayout(LocalSize);
			const FSpawnLayout& L = Layout;
			const float S = L.S;
			const int32 L0 = LayerId;

			// ---- full-screen backdrop + vignette ------------------------------------------------------------------
			ExoUI::DrawRect(OutDrawElements, L0, AllottedGeometry, FVector2D::ZeroVector, LocalSize, FLinearColor(0.016f, 0.014f, 0.020f, 0.80f));
			ExoUI::DrawGradient(OutDrawElements, L0 + 1, AllottedGeometry, FVector2D(0.f, 0.f), FVector2D(LocalSize.X, LocalSize.Y * 0.36f),
				FLinearColor(0.20f, 0.03f, 0.03f, 0.34f), FLinearColor(0.04f, 0.02f, 0.03f, 0.0f), true);
			ExoUI::DrawGradient(OutDrawElements, L0 + 1, AllottedGeometry, FVector2D(0.f, LocalSize.Y * 0.62f), FVector2D(LocalSize.X, LocalSize.Y * 0.38f),
				FLinearColor(0.02f, 0.02f, 0.03f, 0.0f), FLinearColor(0.0f, 0.0f, 0.0f, 0.55f), true);

			// ---- panel ---------------------------------------------------------------------------------------------
			ExoUI::DrawShadow(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 18.f * S, 26.f * S, 0.55f);
			ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 18.f * S,
				FLinearColor(0.055f, 0.056f, 0.066f, 0.95f), FLinearColor(0.93f, 0.27f, 0.27f, 0.42f), 1.4f * S);
			// thin red accent line at the top edge
			ExoUI::DrawGradient(OutDrawElements, L0 + 4, AllottedGeometry, FVector2D(L.Panel.X + 26.f * S, L.Panel.Y + 1.5f * S), FVector2D(L.Panel.W - 52.f * S, 2.f * S),
				ExoUI::ColRed, WithA(ExoUI::ColRed, 0.0f), false);

			// ---- skull emblem --------------------------------------------------------------------------------------
			{
				const FVector2D C(L.Panel.Center().X, L.Panel.Y + 56.f * S);
				ExoUI::DrawCircle(OutDrawElements, L0 + 5, AllottedGeometry, C, 38.f * S, FLinearColor(0.93f, 0.27f, 0.27f, 0.10f), WithA(ExoUI::ColRed, 0.55f), 1.6f * S);
				const float U1 = 12.5f * S; // skull radius unit
				// cranium
				ExoUI::DrawCircle(OutDrawElements, L0 + 6, AllottedGeometry, FVector2D(C.X, C.Y - 3.f * S), U1, FLinearColor(0.93f, 0.92f, 0.90f, 1.f));
				// jaw
				ExoUI::DrawRounded(OutDrawElements, L0 + 6, AllottedGeometry, FVector2D(C.X - 7.2f * S, C.Y + 3.f * S), FVector2D(14.4f * S, 12.5f * S), 3.5f * S, FLinearColor(0.90f, 0.89f, 0.87f, 1.f));
				// eyes + nose
				ExoUI::DrawCircle(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(C.X - 4.8f * S, C.Y - 4.2f * S), 3.3f * S, FLinearColor(0.07f, 0.06f, 0.08f, 1.f));
				ExoUI::DrawCircle(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(C.X + 4.8f * S, C.Y - 4.2f * S), 3.3f * S, FLinearColor(0.07f, 0.06f, 0.08f, 1.f));
				ExoUI::DrawRounded(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(C.X - 1.3f * S, C.Y + 2.2f * S), FVector2D(2.6f * S, 3.6f * S), 1.2f * S, FLinearColor(0.07f, 0.06f, 0.08f, 1.f));
				// teeth gaps
				for (int32 i = -1; i <= 1; ++i)
				{
					ExoUI::DrawRect(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(C.X + static_cast<float>(i) * 3.6f * S - 0.6f * S, C.Y + 10.2f * S), FVector2D(1.2f * S, 4.6f * S), FLinearColor(0.07f, 0.06f, 0.08f, 1.f));
				}
				// red glow eyes (tiny inner dots keep the accent visible)
				ExoUI::DrawCircle(OutDrawElements, L0 + 8, AllottedGeometry, FVector2D(C.X - 4.8f * S, C.Y - 4.2f * S), 1.1f * S, ExoUI::ColRed);
				ExoUI::DrawCircle(OutDrawElements, L0 + 8, AllottedGeometry, FVector2D(C.X + 4.8f * S, C.Y - 4.2f * S), 1.1f * S, ExoUI::ColRed);
			}

			// ---- title / subtitle ---------------------------------------------------------------------------------
			const float TitleY = L.Panel.Y + 114.f * S;
			DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, L.Panel.Center().X, TitleY, EXOLOC("Вы погибли", "You died"), 30.f * S, FLinearColor(0.98f, 0.95f, 0.95f, 1.f), true, 0.5f);
			DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, L.Panel.Center().X, TitleY + 32.f * S, EXOLOC("Выберите точку возрождения", "Select respawn point"), 14.f * S, ExoUI::ColTextDim, false, 0.5f);
			ExoUI::DrawRect(OutDrawElements, L0 + 5, AllottedGeometry, FVector2D(L.Panel.X + 28.f * S, L.ListView.Y - 10.f * S), FVector2D(L.Panel.W - 56.f * S, 1.f * S), WithA(ExoUI::ColBorder, 0.9f));

			// ---- option rows --------------------------------------------------------------------------------------
			OutDrawElements.PushClip(FSlateClippingZone(AllottedGeometry.ToPaintGeometry(FVector2D(L.ListView.W + 2.f * S, L.ListView.H + 2.f * S), FSlateLayoutTransform(FVector2D(L.ListView.X, L.ListView.Y)))));
			const int32 Num = DisplayOptions.Num();
			if (Num == 0)
			{
				DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, L.ListView.Center().X, L.ListView.Center().Y, EXOLOC("Нет доступных точек возрождения", "No respawn points available"), 14.f * S, ExoUI::ColTextDim, false, 0.5f);
			}
			const AExoPlayerController* PC = GetPC();
			const int32 LocalPid = (PC && PC->GetProfile()) ? PC->GetProfile()->GetUniquePlayerId() : -1;
			for (int32 i = 0; i < Num; ++i)
			{
				const FExoSpawnOption& Opt = DisplayOptions[i];
				const FRect RowR(L.ListView.X, L.ListView.Y + static_cast<float>(i) * L.RowStride - L.Scroll, L.ListView.W, L.RowH);
				if (RowR.B() < L.ListView.Y - 1.f * S || RowR.Y > L.ListView.B() + 1.f * S)
				{
					continue;
				}
				const bool bSel = (i == Selected);
				const bool bHover = bMouseInside && L.ListView.Contains(LastMousePos) && RowR.Contains(LastMousePos);
				const FLinearColor Fill = bSel ? FLinearColor(0.185f, 0.115f, 0.070f, 0.96f)
					: (bHover ? FLinearColor(0.125f, 0.132f, 0.155f, 0.94f) : FLinearColor(0.082f, 0.088f, 0.104f, 0.86f));
				ExoUI::DrawRounded(OutDrawElements, L0 + 6, AllottedGeometry, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 12.f * S, Fill,
					bSel ? ExoUI::ColAccent : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder), bSel ? 2.0f * S : 1.0f * S);
				if (bSel)
				{
					ExoUI::DrawRounded(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(RowR.X + 1.f * S, RowR.Y + 12.f * S), FVector2D(3.5f * S, RowR.H - 24.f * S), 1.8f * S, ExoUI::ColAccent);
				}
				const float CY = RowR.Y + RowR.H * 0.5f;
				// icon tile
				const FVector2D IconC(RowR.X + 40.f * S, CY);
				const bool bStart = Opt.StructureId < 0;
				if (bStart)
				{
					ExoUI::DrawRounded(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(IconC.X - 21.f * S, IconC.Y - 21.f * S), FVector2D(42.f * S, 42.f * S), 10.f * S, FLinearColor(0.14f, 0.115f, 0.085f, 0.95f), ExoUI::ColAccentLine, 1.f * S);
					ExoUI::DrawIcon(OutDrawElements, L0 + 8, AllottedGeometry, IconC, 24.f * S, FName(TEXT("compass")), ExoUI::ColAccentHi, 1.9f * S);
				}
				else
				{
					ExoUI::DrawRounded(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(IconC.X - 21.f * S, IconC.Y - 21.f * S), FVector2D(42.f * S, 42.f * S), 10.f * S, FLinearColor(0.10f, 0.13f, 0.17f, 0.95f), WithA(ExoUI::ColCyan, 0.55f), 1.f * S);
					ExoUI::DrawItemIcon(OutDrawElements, L0 + 8, AllottedGeometry, IconC, 30.f * S, FName(TEXT("block_base_panel")), FLinearColor(0.66f, 0.86f, 1.0f, 1.f), 1.f);
				}

				// texts
				const float TextX = RowR.X + 74.f * S;
				FString Title;
				FString Sub;
				if (bStart)
				{
					Title = EXOLOC("Точка старта", "Start point");
					Sub = EXOLOC("Начальная точка мира", "World start location");
				}
				else
				{
					Title = FString::Printf(TEXT("%s #%d"), *EXOLOC("База", "Base"), Opt.StructureId);
					if (Opt.OwnerPlayerId != 0 && Opt.OwnerPlayerId == LocalPid)
					{
						Sub = EXOLOC("Ваша база", "Your base");
					}
					else if (Opt.OwnerPlayerId > 0)
					{
						Sub = FString::Printf(TEXT("%s: %s #%d"), *EXOLOC("Владелец", "Owner"), *EXOLOC("Игрок", "Player"), Opt.OwnerPlayerId);
					}
					else
					{
						Sub = EXOLOC("Общая база", "Shared base");
					}
					if (!Opt.Name.IsEmpty() && !Opt.Name.StartsWith(TEXT("База #")) && !Opt.Name.StartsWith(TEXT("Base #")))
					{
						Sub = FString::Printf(TEXT("%s · %s"), *Opt.Name, *Sub);
					}
				}
				const float RightAreaW = 190.f * S;
				const float TitleMaxW = FMath::Max(40.f * S, RowR.R() - RightAreaW - TextX);
				ExoUI::DrawText(OutDrawElements, L0 + 8, AllottedGeometry, FVector2D(TextX, RowR.Y + 12.f * S), ExoUI::Ellipsize(Title, 16.f * S, true, TitleMaxW), 16.f * S, ExoUI::ColText, true);
				ExoUI::DrawText(OutDrawElements, L0 + 8, AllottedGeometry, FVector2D(TextX, RowR.Y + 36.f * S), ExoUI::Ellipsize(Sub, 11.5f * S, false, TitleMaxW), 11.5f * S, bSel ? ExoUI::ColAccentHi : ExoUI::ColTextDim, false);

				// right side: distance + coordinates
				DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, RowR.R() - 18.f * S, CY - 8.f * S, FormatDistance(Opt.DistanceCm), 13.f * S, bSel ? ExoUI::ColText : ExoUI::ColTextDim, true, 1.0f);
				const FString CoordTxt = FString::Printf(TEXT("X %d · Y %d"), static_cast<int32>(FMath::RoundToInt(Opt.LocationCm.X / 100.0)), static_cast<int32>(FMath::RoundToInt(Opt.LocationCm.Y / 100.0)));
				DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, RowR.R() - 18.f * S, CY + 10.f * S, CoordTxt, 10.f * S, ExoUI::ColTextFaint, false, 1.0f);

				// selected check mark
				if (bSel)
				{
					const FVector2D CC(RowR.X + 22.f * S, RowR.Y + 13.f * S);
					ExoUI::DrawCircle(OutDrawElements, L0 + 9, AllottedGeometry, CC, 7.f * S, ExoUI::ColAccent);
					ExoUI::DrawIcon(OutDrawElements, L0 + 10, AllottedGeometry, CC, 9.f * S, FName(TEXT("check")), FLinearColor(0.07f, 0.07f, 0.08f, 1.f), 2.0f * S);
				}
			}
			OutDrawElements.PopClip();

			// scroll indicator
			if (L.MaxScroll > 0.5f)
			{
				const float TrackX = L.ListView.R() - 4.f * S;
				const float ContentH = L.ListView.H + L.MaxScroll;
				const float ThumbH = FMath::Clamp(L.ListView.H * L.ListView.H / FMath::Max(ContentH, 1.f), 26.f * S, L.ListView.H);
				const float ThumbY = L.ListView.Y + (L.ListView.H - ThumbH) * (L.Scroll / FMath::Max(L.MaxScroll, 1.f));
				ExoUI::DrawRounded(OutDrawElements, L0 + 9, AllottedGeometry, FVector2D(TrackX, L.ListView.Y), FVector2D(3.f * S, L.ListView.H), 1.5f * S, FLinearColor(1.f, 1.f, 1.f, 0.06f));
				ExoUI::DrawRounded(OutDrawElements, L0 + 10, AllottedGeometry, FVector2D(TrackX, ThumbY), FVector2D(3.f * S, ThumbH), 1.5f * S, FLinearColor(1.f, 1.f, 1.f, 0.28f));
			}

			// ---- footer: respawn button + hints -------------------------------------------------------------------
			{
				const bool bAny = Num > 0 && Selected != INDEX_NONE;
				const bool bHover = bAny && bMouseInside && L.RespawnBtn.Contains(LastMousePos);
				const FLinearColor Fill = !bAny ? FLinearColor(0.16f, 0.16f, 0.18f, 0.8f) : (bHover ? ExoUI::ColAccentHi : ExoUI::ColAccent);
				ExoUI::DrawShadow(OutDrawElements, L0 + 6, AllottedGeometry, FVector2D(L.RespawnBtn.X, L.RespawnBtn.Y), FVector2D(L.RespawnBtn.W, L.RespawnBtn.H), 11.f * S, 8.f * S, bAny ? 0.30f : 0.0f);
				ExoUI::DrawRounded(OutDrawElements, L0 + 7, AllottedGeometry, FVector2D(L.RespawnBtn.X, L.RespawnBtn.Y), FVector2D(L.RespawnBtn.W, L.RespawnBtn.H), 11.f * S, Fill,
					bAny ? ExoUI::ColAccentHi : ExoUI::ColBorder, 1.2f * S);
				const FLinearColor TxtCol = bAny ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : ExoUI::ColTextFaint;
				const FString BtnTxt = EXOLOC("Возродиться", "Respawn");
				const float BtnTxtW = static_cast<float>(ExoUI::MeasureText(BtnTxt, 16.f * S, true).X);
				const float GroupW = 18.f * S + 8.f * S + BtnTxtW;
				const float GX = L.RespawnBtn.X + (L.RespawnBtn.W - GroupW) * 0.5f;
				const float GCY = L.RespawnBtn.Center().Y;
				ExoUI::DrawIcon(OutDrawElements, L0 + 8, AllottedGeometry, FVector2D(GX + 9.f * S, GCY), 18.f * S, FName(TEXT("play")), TxtCol, 1.9f * S);
				DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, GX + 26.f * S, GCY, BtnTxt, 16.f * S, TxtCol, true);

				// hints left / right of the button
				const float HintY = L.Panel.B() - 26.f * S;
				DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, L.Panel.X + 30.f * S, HintY, EXOLOC("ЛКМ — выбрать", "LMB — select"), 10.5f * S, ExoUI::ColTextFaint, false);
				DrawTextC(OutDrawElements, L0 + 8, AllottedGeometry, L.Panel.R() - 30.f * S, HintY, EXOLOC("Двойной клик / Enter — возродиться", "Double-click / Enter — respawn"), 10.5f * S, ExoUI::ColTextFaint, false, 1.0f);
			}

			return L0 + 20;
		}

		// ------------------------------------------------------------------------------------------------------------
		// Input
		// ------------------------------------------------------------------------------------------------------------
		virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U || !U->IsSpawnSelectOpen())
			{
				return FReply::Unhandled();
			}
			LastMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());
			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				// Right / middle clicks are swallowed: nothing behind the death screen may react.
				return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
			}
			if (Layout.RespawnBtn.Contains(LastMousePos))
			{
				if (Selected != INDEX_NONE)
				{
					SendRespawn();
				}
				return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
			}
			const int32 Row = RowAt(LastMousePos);
			if (Row != INDEX_NONE)
			{
				Selected = Row;
				LastClickRow = Row;
				LastClickTime = FPlatformTime::Seconds();
			}
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
		}

		virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U || !U->IsSpawnSelectOpen())
			{
				return FReply::Unhandled();
			}
			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
			}
			LastMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			ComputeLayout(MyGeometry.GetLocalSize());
			const int32 Row = RowAt(LastMousePos);
			if (Row != INDEX_NONE)
			{
				Selected = Row;
				SendRespawn(); // double-click on a row = choose it
			}
			else if (Layout.RespawnBtn.Contains(LastMousePos) && Selected != INDEX_NONE)
			{
				SendRespawn();
			}
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
		}

		virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			return FReply::Handled();
		}

		virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			LastMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			bMouseInside = true;
			return FReply::Handled();
		}

		virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override
		{
			bMouseInside = false;
		}

		virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			const FVector2D P = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			LastMousePos = P;
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());
			const float Wheel = MouseEvent.GetWheelDelta();
			if (Layout.MaxScroll > 0.5f && FMath::Abs(Wheel) > 0.001f && Layout.Panel.Contains(P))
			{
				Scroll = FMath::Clamp(Scroll - Wheel * Layout.RowStride, 0.f, Layout.MaxScroll);
			}
			return FReply::Handled();
		}

		virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U || !U->IsSpawnSelectOpen())
			{
				return FReply::Unhandled();
			}
			ComputeLayout(MyGeometry.GetLocalSize());
			const FKey Key = InKeyEvent.GetKey();
			const int32 Num = DisplayOptions.Num();
			if (Key == EKeys::Up || Key == EKeys::W)
			{
				if (Num > 0)
				{
					Selected = (Selected == INDEX_NONE) ? 0 : (Selected - 1 + Num) % Num;
					EnsureSelectedVisible();
				}
				return FReply::Handled();
			}
			if (Key == EKeys::Down || Key == EKeys::S)
			{
				if (Num > 0)
				{
					Selected = (Selected == INDEX_NONE) ? 0 : (Selected + 1) % Num;
					EnsureSelectedVisible();
				}
				return FReply::Handled();
			}
			if (Key == EKeys::Enter || Key == EKeys::SpaceBar)
			{
				if (Selected != INDEX_NONE)
				{
					SendRespawn();
				}
				return FReply::Handled();
			}
			if (Key == EKeys::Escape)
			{
				// The death screen stays until the player respawns: Esc is swallowed here.
				return FReply::Handled();
			}
			// Swallow every other gameplay key (I / B / F / chat / hotbar) while dead.
			return FReply::Handled();
		}

	private:
		AExoPlayerController* GetPC() const
		{
			UExoUISubsystem* U = UI.Get();
			return U ? U->GetExoPC() : nullptr;
		}

		static FString MakeOptionsKey(const TArray<FExoSpawnOption>& Options)
		{
			FString Key;
			for (const FExoSpawnOption& O : Options)
			{
				Key += FString::Printf(TEXT("%d:%d:%d|"), O.StructureId, FMath::RoundToInt(O.DistanceCm), O.OwnerPlayerId);
			}
			return Key;
		}

		void ComputeLayout(const FVector2D& Size) const
		{
			FSpawnLayout& L = Layout;
			L = FSpawnLayout();
			L.Size = Size;
			const float S = ExoUI::Scale(Size);
			L.S = S;
			UExoUISubsystem* U = UI.Get();
			if (U)
			{
				DisplayOptions = U->GetSpawnOptions();
			}
			else
			{
				DisplayOptions.Reset();
			}
			if (DisplayOptions.Num() == 0)
			{
				// Always offer at least the world start point fallback.
				FExoSpawnOption Fallback;
				Fallback.StructureId = -1;
				Fallback.Name = TEXT("Точка старта");
				DisplayOptions.Add(Fallback);
			}
			const int32 Num = DisplayOptions.Num();
			L.RowH = 64.f * S;
			L.RowStride = 72.f * S;
			const float Margin = 24.f * S;
			const float PanelW = FMath::Min(780.f * S, FMath::Max(320.f * S, static_cast<float>(Size.X) - Margin * 2.f));
			const float ListHNeeded = static_cast<float>(Num) * L.RowStride - (L.RowStride - L.RowH);
			const float ListMaxH = FMath::Max(80.f * S, static_cast<float>(Size.Y) - 110.f * S - 300.f * S);
			const float ListH = FMath::Min(ListHNeeded, ListMaxH);
			const float PanelH = 176.f * S + ListH + 96.f * S;
			const float PX = (static_cast<float>(Size.X) - PanelW) * 0.5f;
			const float PY = FMath::Max(10.f * S, (static_cast<float>(Size.Y) - PanelH) * 0.5f);
			L.Panel = FRect(PX, PY, PanelW, PanelH);
			L.ListView = FRect(PX + 20.f * S, PY + 176.f * S, PanelW - 40.f * S, ListH);
			const float BtnW = FMath::Min(300.f * S, PanelW - 60.f * S);
			const float BtnH = 48.f * S;
			L.RespawnBtn = FRect(PX + (PanelW - BtnW) * 0.5f, L.ListView.B() + 20.f * S, BtnW, BtnH);
			L.MaxScroll = FMath::Max(0.f, ListHNeeded - ListH);
			Scroll = FMath::Clamp(Scroll, 0.f, L.MaxScroll);
			L.Scroll = Scroll;
			if (Selected == INDEX_NONE && Num > 0)
			{
				Selected = 0;
			}
			Selected = FMath::Clamp(Selected, 0, FMath::Max(0, Num - 1));
		}

		void EnsureSelectedVisible()
		{
			if (Selected == INDEX_NONE || Layout.MaxScroll <= 0.5f)
			{
				return;
			}
			const float Top = static_cast<float>(Selected) * Layout.RowStride;
			const float Bottom = Top + Layout.RowH;
			if (Top < Scroll)
			{
				Scroll = Top;
			}
			else if (Bottom > Scroll + Layout.ListView.H)
			{
				Scroll = FMath::Min(Bottom - Layout.ListView.H, Layout.MaxScroll);
			}
		}

		int32 RowAt(const FVector2D& P) const
		{
			if (!Layout.ListView.Contains(P) || DisplayOptions.Num() == 0)
			{
				return INDEX_NONE;
			}
			const float LocalY = static_cast<float>(P.Y) - Layout.ListView.Y + Layout.Scroll;
			const int32 Row = FMath::FloorToInt(LocalY / Layout.RowStride);
			const float InRow = LocalY - static_cast<float>(Row) * Layout.RowStride;
			if (Row < 0 || Row >= DisplayOptions.Num() || InRow > Layout.RowH)
			{
				return INDEX_NONE;
			}
			return Row;
		}

		void SendRespawn()
		{
			UExoUISubsystem* U = UI.Get();
			if (!U || !DisplayOptions.IsValidIndex(Selected))
			{
				return;
			}
			const FExoSpawnOption& Opt = DisplayOptions[Selected];
			AExoPlayerController* PC = GetPC();
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: spawn select -> Server_RequestRespawn(structure=%d, '%s')."), Opt.StructureId, *Opt.Name);
			if (PC)
			{
				PC->Server_RequestRespawn(Opt.StructureId);
			}
		}

	private:
		TWeakObjectPtr<UExoUISubsystem> UI;

		mutable FVector2D LastMousePos = FVector2D::ZeroVector;
		mutable bool bMouseInside = false;
		mutable FSpawnLayout Layout;
		mutable TArray<FExoSpawnOption> DisplayOptions;

		mutable int32 Selected = 0;
		int32 LastClickRow = INDEX_NONE;
		double LastClickTime = -100.0;
		bool bWasOpen = false;
		mutable float Scroll = 0.f;
		FString LastOptionsKey;
	};

} // namespace ExoSpawnSelectPrivate

using namespace ExoSpawnSelectPrivate;

namespace ExoUI
{
	TSharedRef<SWidget> CreateSpawnSelectWidget(UExoUISubsystem* UISubsystem)
	{
		return SNew(SExoSpawnSelect, UISubsystem);
	}
}
