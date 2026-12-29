// ExoWorld UI — Inventory / Craft / Build window (Agent INVENTORY-UI).
// One custom-painted SLeafWidget fills the viewport and draws the right-side dark-glass panel with three tabs:
//   Инвентарь (filter chips + 6x5 item grid + details pane + drag/split/drop/hotbar/context menu)
//   Крафт     (recipe list + ingredients/details + Craft button)
//   Строительство (block list + software-rasterized 3D cube preview + cost/status + Select button)
// All text goes through EXOLOC(Ru, En); every mutation is a server-authoritative Request* call on
// UExoInventoryComponent (the widget never edits replicated slots directly).
#include "UI/ExoUIWidgets.h"
#include "UI/ExoUISubsystem.h"
#include "UI/ExoUIStyle.h"
#include "UI/ExoBlockPreviewSubsystem.h"
#include "UI/ExoLocalization.h"

#include "Character/ExoPlayerController.h"
#include "Construction/ExoBlockRegistry.h"
#include "Core/ExoLog.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoProfileComponent.h"

#include "Widgets/SLeafWidget.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Clipping.h"
#include "Rendering/DrawElements.h"
#include "Styling/SlateBrush.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture.h"
#include "TextureResource.h"
#include "UObject/StrongObjectPtr.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Containers/Ticker.h"

// Named namespace (not anonymous) so unity builds never collide with the other UI translation units' helpers
// (SExoControlPanel.cpp used to define the same FRect / WithA / DrawTextC helpers in the same unity blob).
namespace ExoInventoryPrivate
{
	// ====================================================================================================================
	// Small helpers
	// ====================================================================================================================
	const int32 PreviewTexSize = 192;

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

	FRect InflateRect(const FRect& R, float DX, float DY)
	{
		return FRect(R.X - DX, R.Y - DY, R.W + DX * 2.f, R.H + DY * 2.f);
	}

	const TCHAR* const GTabRu[3] = { TEXT("Инвентарь"), TEXT("Крафт"), TEXT("Строительство") };
	const TCHAR* const GTabEn[3] = { TEXT("Inventory"), TEXT("Craft"), TEXT("Building") };

	/** Localised item category label (same wording as ExoItems::CategoryLabel, guaranteed bilingual). */
	FString ItemCategoryLabel(EExoItemCategory Cat)
	{
		switch (Cat)
		{
		case EExoItemCategory::Resource:  return EXOLOC("Ресурсы", "Resources");
		case EExoItemCategory::Ore:       return EXOLOC("Руды", "Ores");
		case EExoItemCategory::Component: return EXOLOC("Компоненты", "Components");
		case EExoItemCategory::Tool:      return EXOLOC("Инструменты", "Tools");
		default:                          return EXOLOC("Прочее", "Misc");
		}
	}

	/** Localised recipe category label (CORE localises it; tiny fallback map in case only Russian is returned). */
	FString RecipeCategoryLabelDisp(const FExoCraftRecipe& R)
	{
		FString L = ExoItems::RecipeCategoryLabel(R);
		if (L.IsEmpty())
		{
			L = R.Category;
		}
		if (ExoLoc::GetLanguage() == EExoLanguage::English)
		{
			if (L == TEXT("Материалы")) { return TEXT("Materials"); }
			if (L == TEXT("Инструменты")) { return TEXT("Tools"); }
			if (L == TEXT("Прочее")) { return TEXT("Misc"); }
		}
		return L;
	}

	FString BlockCategoryLabelDisp(EExoBlockCategory Cat)
	{
		FString L = ExoBlocks::CategoryLabel(Cat);
		if (L.IsEmpty())
		{
			// Stage 5.3: blocks are grouped by purpose (Construction / Storage / Production / Energy / Control).
			switch (Cat)
			{
			case EExoBlockCategory::Construction: L = EXOLOC("Строительные блоки", "Construction blocks"); break;
			case EExoBlockCategory::Storage:      L = EXOLOC("Хранение", "Storage"); break;
			case EExoBlockCategory::Production:   L = EXOLOC("Производство", "Production"); break;
			case EExoBlockCategory::Energy:       L = EXOLOC("Энергия", "Energy"); break;
			case EExoBlockCategory::Control:      L = EXOLOC("Управление", "Control"); break;
			case EExoBlockCategory::Movement:     L = EXOLOC("Движение", "Movement"); break;
			default:                              L = EXOLOC("Прочее", "Other"); break;
			}
		}
		if (ExoLoc::GetLanguage() == EExoLanguage::English)
		{
			// ExoBlocks::CategoryLabel is localised through ExoLoc; keep an EN fallback in case only the RU string arrives.
			if (L == TEXT("Строительные блоки")) { return TEXT("Construction blocks"); }
			if (L == TEXT("Хранение")) { return TEXT("Storage"); }
			if (L == TEXT("Производство")) { return TEXT("Production"); }
			if (L == TEXT("Энергия")) { return TEXT("Energy"); }
			if (L == TEXT("Управление")) { return TEXT("Control"); }
			if (L == TEXT("Движение")) { return TEXT("Movement"); }
			if (L == TEXT("Прочее")) { return TEXT("Other"); }
		}
		return L;
	}

	FString FormatNum(float V)
	{
		FString S = FString::Printf(TEXT("%.2f"), V);
		while (S.Contains(TEXT(".")) && S.EndsWith(TEXT("0")))
		{
			S.LeftChopInline(1);
		}
		if (S.EndsWith(TEXT(".")))
		{
			S.LeftChopInline(1);
		}
		return S;
	}

	/** "100" -> "1", "50" -> "0.5", "25" -> "0.25". */
	FString FormatMeters(float Cm)
	{
		const float M = Cm / 100.f;
		if (FMath::Abs(M - FMath::RoundToFloat(M)) < 0.001f)
		{
			return FString::Printf(TEXT("%d"), FMath::RoundToInt(M));
		}
		FString S = FString::Printf(TEXT("%.2f"), M);
		while (S.EndsWith(TEXT("0")))
		{
			S.LeftChopInline(1);
		}
		if (S.EndsWith(TEXT(".")))
		{
			S.LeftChopInline(1);
		}
		return S;
	}

	/** "1 × 1 × 1 м" / "0.5 × 0.5 × 0.5 m". */
	FString FormatBlockSize(float SizeCm)
	{
		const FString M = FormatMeters(SizeCm);
		const FString Unit = EXOLOC("м", "m");
		return FString::Printf(TEXT("%s × %s × %s %s"), *M, *M, *M, *Unit);
	}

	/** Physical footprint for a structure grid kind: cells × 1 m (Big) or cells × 0.25 m (Small). E.g. "2×1×1 м". */
	FString FormatBlockDims(const FIntVector& Cells, int32 GridKind)
	{
		const float CellM = GridKind == 0 ? 1.0f : 0.25f;
		const FString X = FormatMeters((float)Cells.X * CellM * 100.f);
		const FString Y = FormatMeters((float)Cells.Y * CellM * 100.f);
		const FString Z = FormatMeters((float)Cells.Z * CellM * 100.f);
		return FString::Printf(TEXT("%s×%s×%s %s"), *X, *Y, *Z, *EXOLOC("м", "m"));
	}

	/** "4× Планка, 6× Железный слиток, ..." compact cost summary. */
	FString CompactCostText(const TArray<FExoCraftIngredient>& Cost)
	{
		FString Out;
		for (int32 i = 0; i < Cost.Num(); ++i)
		{
			if (i > 0)
			{
				Out += TEXT(", ");
			}
			Out += FString::Printf(TEXT("%d× %s"), FMath::Max(1, Cost[i].Count), *ExoItems::DisplayName(Cost[i].ItemId));
		}
		return Out;
	}

	// Vertically centred single-line text. X is the left edge / centre / right edge depending on AlignX.
	float DrawTextC(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Text, float SizePx, const FLinearColor& Color, bool bBold = false, float AlignX = 0.0f, bool bShadow = false)
	{
		if (Text.IsEmpty())
		{
			return 0.f;
		}
		const FVector2D M = ExoUI::MeasureText(Text, SizePx, bBold);
		ExoUI::DrawText(Out, Layer, Geo, FVector2D(X, CenterY - (float)M.Y * 0.5f), Text, SizePx, Color, bBold, AlignX, bShadow);
		return (float)M.X;
	}

	/** Word-wraps Text to MaxWidth (pixels) and at most MaxLines lines; adds an ellipsis when truncated. */
	void WrapText(const FString& Text, float SizePx, bool bBold, float MaxWidth, int32 MaxLines, TArray<FString>& OutLines)
	{
		OutLines.Reset();
		if (Text.IsEmpty() || MaxLines <= 0 || MaxWidth <= 4.f)
		{
			return;
		}
		TArray<FString> Paragraphs;
		Text.ParseIntoArray(Paragraphs, TEXT("\n"), false);
		bool bTruncated = false;
		for (int32 ParaIdx = 0; ParaIdx < Paragraphs.Num() && !bTruncated; ++ParaIdx)
		{
			const FString& Para = Paragraphs[ParaIdx];
			TArray<FString> Words;
			Para.ParseIntoArray(Words, TEXT(" "), true);
			if (Words.Num() == 0)
			{
				if (OutLines.Num() >= MaxLines)
				{
					bTruncated = true;
					break;
				}
				OutLines.Add(FString());
				continue;
			}
			FString Cur;
			for (int32 WI = 0; WI < Words.Num(); ++WI)
			{
				const FString& W = Words[WI];
				const FString Try = Cur.IsEmpty() ? W : Cur + TEXT(" ") + W;
				if ((float)ExoUI::MeasureText(Try, SizePx, bBold).X <= MaxWidth)
				{
					Cur = Try;
					continue;
				}
				if (Cur.IsEmpty())
				{
					// A single word wider than the line: place it (ellipsized) on its own line.
					if (OutLines.Num() >= MaxLines)
					{
						bTruncated = true;
						break;
					}
					OutLines.Add(ExoUI::Ellipsize(W, SizePx, bBold, MaxWidth));
					continue;
				}
				if (OutLines.Num() >= MaxLines)
				{
					bTruncated = true;
					break;
				}
				OutLines.Add(Cur);
				Cur = W;
				if (OutLines.Num() >= MaxLines)
				{
					// No room left for the pending word.
					bTruncated = true;
					Cur.Reset();
					break;
				}
			}
			if (bTruncated)
			{
				break;
			}
			if (!Cur.IsEmpty())
			{
				if (OutLines.Num() >= MaxLines)
				{
					bTruncated = true;
					break;
				}
				OutLines.Add(Cur);
			}
			if (OutLines.Num() >= MaxLines && ParaIdx + 1 < Paragraphs.Num())
			{
				bTruncated = true;
				break;
			}
		}
		if (bTruncated && OutLines.Num() > 0)
		{
			OutLines.Last() = ExoUI::Ellipsize(OutLines.Last() + TEXT("…"), SizePx, bBold, MaxWidth);
			if (OutLines.Num() > MaxLines)
			{
				OutLines.SetNum(MaxLines);
			}
		}
	}

	const TArray<FExoItemStack> GEmptySlots;

	// QA-only overrides used by the deferred inventory script (Exo.UI.QAInvScript: "bfilter <n>", "bselect <blockId>"):
	// -1 / empty = off. Never touched by gameplay code.
	int32 GQABuildFilterOverride = -1;
	FString GQABuildSelectOverride;

	int32 FindFreeHotbarCell(const UExoInventoryComponent* Inv)
	{
		if (!Inv)
		{
			return INDEX_NONE;
		}
		for (int32 i = 0; i < UExoInventoryComponent::NumHotbar; ++i)
		{
			if (Inv->GetHotbarSlot(i) == INDEX_NONE)
			{
				return i;
			}
		}
		return INDEX_NONE;
	}

	// ====================================================================================================================
	// Layout (recomputed from LocalSize each paint / handler; shared by painting and hit-testing)
	// ====================================================================================================================
	struct FInvLayout
	{
		float S = 1.f;
		FVector2D LocalSize = FVector2D::ZeroVector;
		FRect Panel;
		FRect CloseBtn;
		FVector2D HeaderIconCenter = FVector2D::ZeroVector;
		float HeaderIconSize = 22.f;
		FVector2D HeaderTitlePos = FVector2D::ZeroVector;
		FRect Tabs[3];
		float TabsY = 0.f, TabsH = 0.f;
		float SeparatorY = 0.f;
		float LX = 0.f, RX = 0.f, InnerW = 0.f;
		float ContentTop = 0.f;
		FRect ChipsRow;
		FRect Chips[8];
		TArray<FString> ChipLabels;
		TArray<FString> ChipKeys;
		int32 ChipCount = 0;
		float ColsTop = 0.f, ColsBottom = 0.f, ColsH = 0.f;
		float LeftW = 0.f;
		FRect LeftView;
		FRect Details;
		FRect PreviewCard;
		FRect ActionBtn;
		bool bHasAction = false;
		float RowH =0.f, RowStride = 0.f;
		float MaxScroll = 0.f;
		bool bScrollbar = false;
		FRect ScrollTrack, ScrollThumb;
		// context menu (up to 11 entries: optional "Eat" + Drop + Split + Assign 1..8)
		FRect ContextMenu;
		FRect ContextItems[12];
		float ContextSeparatorY = 0.f;
		int32 ContextCount = 0;
		// footer
		float FooterSepY = 0.f;
		float FooterCenterY = 0.f;
		EExoInventoryTab Tab = EExoInventoryTab::Inventory;
	};

	// ====================================================================================================================
	// SExoInventory
	// ====================================================================================================================
	class SExoInventory : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SExoInventory) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, UExoUISubsystem* InUI)
		{
			UI = InUI;
			SetCanTick(false);
		}

		virtual ~SExoInventory()
		{
			if (UExoInventoryComponent* Inv = BoundInv.Get())
			{
				Inv->OnInventoryChanged.RemoveAll(this);
				Inv->OnHotbarChanged.RemoveAll(this);
			}
			// Stage 5.2: stop the 3D block preview captures as soon as the widget goes away.
			if (UExoBlockPreviewSubsystem* Prev = PreviewSub.Get())
			{
				Prev->SetActive(false);
			}
		}

		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(1920.0, 1080.0); }
		virtual bool SupportsKeyboardFocus() const override { return true; }

		// ------------------------------------------------------------------------------------------------------------
		// Event handlers from the inventory component
		// ------------------------------------------------------------------------------------------------------------
		void HandleInventoryChanged()
		{
			++DataRev;
			if (bContextOpen)
			{
				if (GetSlotSafe(GetInv(), ContextSlot).IsEmpty())
				{
					bContextOpen = false;
				}
			}
			if ((bDragging || bDragCandidate) && DragSlot != INDEX_NONE)
			{
				if (GetSlotSafe(GetInv(), DragSlot).IsEmpty())
				{
					bDragCandidate = false;
					bDragging = false;
					DragSlot = INDEX_NONE;
					if (HasMouseCapture())
					{
						FSlateApplication::Get().ReleaseAllPointerCapture();
					}
				}
			}
		}

		void HandleHotbarChanged()
		{
			++DataRev;
		}

		// ------------------------------------------------------------------------------------------------------------
		// OnPaint
		// ------------------------------------------------------------------------------------------------------------
		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
			Now = FPlatformTime::Seconds();
			// If the widget was hidden for a while (window closed / menu), drop stale pointer state.
			if (LastPaintTime > 0.0 && (Now - LastPaintTime) > 0.5)
			{
				bMouseInside = false;
				bContextOpen = false;
				bDragCandidate = false;
				bDragging = false;
				DragSlot = INDEX_NONE;
				bPreviewDrag = false;
				ScrollDragMode = 0;
			}
			const float Dt = (LastPaintTime > 0.0) ? FMath::Clamp((float)(Now - LastPaintTime), 0.f, 0.05f) : 0.016f;
			LastPaintTime = Now;

			UExoUISubsystem* U = UI.Get();
			if (!U || LocalSize.X < 8.f || LocalSize.Y < 8.f)
			{
				return LayerId;
			}

			UExoInventoryComponent* Inv = GetInv();
			BindInventory(Inv);

			// First time we see inventory data: preselect the first non-empty slot so the details pane is populated.
			if (!bInitSelectionDone && Inv)
			{
				bInitSelectionDone = true;
				if (GetSlotSafe(Inv, SelectedSlot).IsEmpty())
				{
					const TArray<FExoItemStack>& SlotsNow = Inv->GetSlots();
					for (int32 i = 0; i < UExoInventoryComponent::NumSlots && i < SlotsNow.Num(); ++i)
					{
						if (!SlotsNow[i].IsEmpty())
						{
							SelectedSlot = i;
							break;
						}
					}
				}
			}

			// Tab transition fade (~0.12 s)
			const EExoInventoryTab Tab = (EExoInventoryTab)FMath::Clamp((int32)U->GetInventoryTab(), 0, 2);

			// Stage 5.2: keep the real 3D block preview subsystem hot only while the Build tab is being painted.
			// (SetActive(true) on every paint refreshes its activity timer; captures stop ~0.75 s after the last paint.)
			{
				PreviewSub = nullptr;
				if (UWorld* W = U->GetWorld())
				{
					if (UExoBlockPreviewSubsystem* Prev = W->GetSubsystem<UExoBlockPreviewSubsystem>())
					{
						PreviewSub = Prev;
						Prev->SetActive(Tab == EExoInventoryTab::Build);
					}
				}
			}

			if (!bHasPaintedOnce)
			{
				bHasPaintedOnce = true;
				LastPaintedTab = Tab;
				TabFadeStart = Now - 1.0;
			}
			if (Tab != LastPaintedTab)
			{
				LastPaintedTab = Tab;
				TabFadeStart = Now;
				bContextOpen = false;
			}
			const float FadeT = FMath::Clamp((float)((Now - TabFadeStart) / 0.12), 0.f, 1.f);
			const float Alpha = FMath::InterpEaseOut(0.f, 1.f, FadeT, 2.f);

			// Layout once (clamps scroll targets for the active tab), then smooth scroll, then refresh the layout
			// so the scrollbar thumbs use the interpolated offsets.
			ComputeLayout(LocalSize);
			InvScrollDisp = FMath::FInterpTo(InvScrollDisp, InvScrollTarget, Dt, 22.f);
			CraftScrollDisp = FMath::FInterpTo(CraftScrollDisp, CraftScrollTarget, Dt, 22.f);
			BuildScrollDisp = FMath::FInterpTo(BuildScrollDisp, BuildScrollTarget, Dt, 22.f);
			if (FMath::Abs(InvScrollDisp - InvScrollTarget) < 0.25f) { InvScrollDisp = InvScrollTarget; }
			if (FMath::Abs(CraftScrollDisp - CraftScrollTarget) < 0.25f) { CraftScrollDisp = CraftScrollTarget; }
			if (FMath::Abs(BuildScrollDisp - BuildScrollTarget) < 0.25f) { BuildScrollDisp = BuildScrollTarget; }
			ComputeLayout(LocalSize);

			const float S = Layout.S;
			const FInvLayout& L = Layout;
			const int32 L0 = LayerId;

			// ---- panel -----------------------------------------------------------------------------------------
			ExoUI::DrawShadow(OutDrawElements, L0, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 14.f * S, 24.f * S, 0.42f);
			ExoUI::DrawRounded(OutDrawElements, L0 + 1, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 14.f * S,
				FLinearColor(0.050f, 0.056f, 0.066f, 0.86f), ExoUI::ColBorder, 1.f * S);
			ExoUI::DrawRounded(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.Panel.X + 16.f * S, L.Panel.Y + 1.f * S), FVector2D(L.Panel.W - 32.f * S, 1.f * S), 0.5f * S, FLinearColor(1.f, 1.f, 1.f, 0.07f));

			// ---- header ----------------------------------------------------------------------------------------
			const bool bQuick = U->IsQuickBuildOpen();
			const FName HeaderIcon = bQuick ? FName(TEXT("hammer")) : FName(TEXT("bag"));
			ExoUI::DrawIcon(OutDrawElements, L0 + 3, AllottedGeometry, L.HeaderIconCenter, L.HeaderIconSize, HeaderIcon, ExoUI::ColAccent, 2.0f);
			const FString HeaderTitle = bQuick ? EXOLOC("Строительство", "Building") : EXOLOC("Инвентарь", "Inventory");
			DrawTextC(OutDrawElements, L0 + 3, AllottedGeometry, L.HeaderTitlePos.X, L.HeaderTitlePos.Y, HeaderTitle, 19.f * S, ExoUI::ColText, true);

			const bool bCloseHover = bMouseInside && L.CloseBtn.Contains(LastMousePos);
			if (bCloseHover)
			{
				ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(L.CloseBtn.X, L.CloseBtn.Y), FVector2D(L.CloseBtn.W, L.CloseBtn.H), 8.f * S, ExoUI::ColSlotHi, ExoUI::ColBorderHi, 1.f * S);
			}
			ExoUI::DrawIcon(OutDrawElements, L0 + 4, AllottedGeometry, L.CloseBtn.Center(), 14.f * S, FName(TEXT("close")), bCloseHover ? ExoUI::ColText : ExoUI::ColTextDim, 1.8f);

			// ---- tabs ------------------------------------------------------------------------------------------
			for (int32 i = 0; i < 3; ++i)
			{
				const FRect& T = L.Tabs[i];
				const bool bActive = (i == (int32)Tab);
				const bool bHover = bMouseInside && T.Contains(LastMousePos);
				if (bActive)
				{
					ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(T.X, T.Y), FVector2D(T.W, T.H), 9.f * S, FLinearColor(0.115f, 0.126f, 0.148f, 0.92f));
				}
				else if (bHover)
				{
					ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(T.X, T.Y), FVector2D(T.W, T.H), 9.f * S, FLinearColor(1.f, 1.f, 1.f, 0.045f));
				}
				const FString Label = ExoLoc::Tr(GTabRu[i], GTabEn[i]);
				const FLinearColor TabCol = bActive ? ExoUI::ColText : (bHover ? FLinearColor(0.86f, 0.87f, 0.90f, 1.f) : ExoUI::ColTextDim);
				DrawTextC(OutDrawElements, L0 + 4, AllottedGeometry, T.X + T.W * 0.5f, T.Y + T.H * 0.5f - 1.f * S, Label, 14.f * S, TabCol, bActive, 0.5f);
				if (bActive)
				{
					ExoUI::DrawRounded(OutDrawElements, L0 + 5, AllottedGeometry, FVector2D(T.X + 12.f * S, T.B() - 3.f * S), FVector2D(T.W - 24.f * S, 3.f * S), 1.5f * S, ExoUI::ColAccent);
				}
			}
			ExoUI::DrawRect(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.LX, L.SeparatorY), FVector2D(L.RX - L.LX, 1.f * S), ExoUI::ColBorder);

			// ---- body (clipped to the content region below the tabs) -------------------------------------------
			{
				const float ClipX = L.LX - 8.f * S;
				const float ClipY = L.ContentTop - 8.f * S;
				const float ClipW = (L.RX - L.LX) + 16.f * S;
				const float ClipH = (L.FooterSepY - 2.f * S) - ClipY;
				if (ClipW > 4.f && ClipH > 4.f)
				{
					OutDrawElements.PushClip(FSlateClippingZone(AllottedGeometry.ToPaintGeometry(FVector2D(ClipW, ClipH), FSlateLayoutTransform(FVector2D(ClipX, ClipY)))));
					switch (Tab)
					{
					case EExoInventoryTab::Inventory: PaintInventoryBody(OutDrawElements, L0 + 6, AllottedGeometry, S, Alpha); break;
					case EExoInventoryTab::Craft:     PaintCraftBody(OutDrawElements, L0 + 6, AllottedGeometry, S, Alpha); break;
					default:                          PaintBuildBody(OutDrawElements, L0 + 6, AllottedGeometry, S, Alpha); break;
					}
					OutDrawElements.PopClip();
				}
			}

			// ---- footer ----------------------------------------------------------------------------------------
			ExoUI::DrawRect(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.LX, L.FooterSepY), FVector2D(L.RX - L.LX, 1.f * S), ExoUI::ColBorder);
			PaintFooter(OutDrawElements, L0 + 6, AllottedGeometry, S, Tab);

			// ---- context menu ----------------------------------------------------------------------------------
			PaintContextMenu(OutDrawElements, L0 + 20, AllottedGeometry, S);

			// ---- hotbar drop target highlight + drag ghosts ------------------------------------------------------
			{
				const bool bItemDrag = bDragging && DragSlot != INDEX_NONE && Tab == EExoInventoryTab::Inventory;
				const bool bBlockDrag = bBlockDragCandidate && bBlockDragging && !BlockDragId.IsNone();
				const FVector2D GhostPos = bBlockDrag ? BlockDragPos : DragPos;
				const int32 HotSlot = (bItemDrag || bBlockDrag) ? HotbarSlotAt(GhostPos) : INDEX_NONE;
				if (HotSlot != INDEX_NONE)
				{
					// Valid drop target on the HUD hotbar: orange highlight + hint label above the cell.
					const FBox2D& HR = HotbarRects[HotSlot];
					const FVector2D HPos(HR.Min.X, HR.Min.Y);
					const FVector2D HSize(HR.Max.X - HR.Min.X, HR.Max.Y - HR.Min.Y);
					ExoUI::DrawShadow(OutDrawElements, L0 + 21, AllottedGeometry, HPos, HSize, 9.f * S, 9.f * S, 0.40f);
					ExoUI::DrawRounded(OutDrawElements, L0 + 22, AllottedGeometry, HPos - FVector2D(2.f * S, 2.f * S), HSize + FVector2D(4.f * S, 4.f * S), 10.f * S,
						FLinearColor(1.f, 0.43f, 0.06f, 0.22f), ExoUI::ColAccent, 2.4f * S);
					const FString Txt = bBlockDrag ? EXOLOC("Закрепить на панели", "Pin to hotbar") : EXOLOC("Назначить на панели", "Assign to hotbar");
					const float BW = (float)ExoUI::MeasureText(Txt, 10.5f * S, true).X + 16.f * S;
					const float BX = FMath::Clamp((float)HPos.X + (float)HSize.X * 0.5f - BW * 0.5f, 6.f * S, (float)LocalSize.X - BW - 6.f * S);
					const float BY = (float)HPos.Y - 26.f * S;
					ExoUI::DrawRounded(OutDrawElements, L0 + 23, AllottedGeometry, FVector2D(BX, BY), FVector2D(BW, 20.f * S), 6.f * S, FLinearColor(1.f, 0.43f, 0.06f, 0.92f));
					DrawTextC(OutDrawElements, L0 + 24, AllottedGeometry, BX + BW * 0.5f, BY + 10.f * S, Txt, 10.5f * S, FLinearColor(0.07f, 0.07f, 0.08f, 1.f), true, 0.5f);
				}
				if (bItemDrag)
				{
					const FExoItemStack Stack = GetSlotSafe(Inv, DragSlot);
					if (!Stack.IsEmpty())
					{
						if (const FExoItemDef* Def = ExoItems::Find(Stack.ItemId))
						{
							ExoUI::DrawCircle(OutDrawElements, L0 + 26, AllottedGeometry, DragPos, 25.f * S, FLinearColor(0.f, 0.f, 0.f, 0.38f));
							ExoUI::DrawItemIcon(OutDrawElements, L0 + 27, AllottedGeometry, DragPos, 44.f * S, Def->IconId, Def->Tint, 0.9f);
							if (Stack.Count > 1)
							{
								ExoUI::DrawText(OutDrawElements, L0 + 28, AllottedGeometry, FVector2D(DragPos.X + 21.f * S, DragPos.Y + 11.f * S), FString::Printf(TEXT("%d"), Stack.Count), 12.f * S, ExoUI::ColText, true, 1.0f, true);
							}
						}
					}
				}
				else if (bBlockDrag)
				{
					// Block drag ghost: the block's icon tile at the cursor (block glyph + tint from the registry).
					if (const FExoBlockDef* BDef = ExoBlocks::Find(BlockDragId))
					{
						ExoUI::DrawCircle(OutDrawElements, L0 + 26, AllottedGeometry, GhostPos, 25.f * S, FLinearColor(0.f, 0.f, 0.f, 0.40f));
						ExoUI::DrawItemIcon(OutDrawElements, L0 + 27, AllottedGeometry, GhostPos, 44.f * S, BDef->IconId, BDef->Tint, 1.f);
						ExoUI::DrawText(OutDrawElements, L0 + 28, AllottedGeometry, FVector2D(GhostPos.X + 20.f * S, GhostPos.Y + 12.f * S), EXOLOC("Блок", "Block"), 8.5f * S, ExoUI::ColAccentHi, true, 1.0f, true);
					}
				}
			}

			return L0 + 32;
		}

		// ------------------------------------------------------------------------------------------------------------
		// Mouse / keyboard
		// ------------------------------------------------------------------------------------------------------------
		virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U)
			{
				return FReply::Unhandled();
			}
			const FVector2D Size = MyGeometry.GetLocalSize();
			const FVector2D P = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			LastMousePos = P;
			bMouseInside = true;
			ComputeLayout(Size);

			UExoInventoryComponent* Inv = GetInv();
			const FKey Button = MouseEvent.GetEffectingButton();
			const EExoInventoryTab Tab = Layout.Tab;

			if (Button == EKeys::LeftMouseButton)
			{
				// Open context menu: click on an entry executes it; any click closes the menu.
				if (bContextOpen)
				{
					const int32 Hit = HitContext(P);
					if (Hit >= 0)
					{
						ExecuteContextItem(Hit);
					}
					bContextOpen = false;
					return FocusReply();
				}

				if (Layout.CloseBtn.Contains(P))
				{
					U->CloseInventory();
					return FReply::Handled();
				}

				for (int32 i = 0; i < 3; ++i)
				{
					if (Layout.Tabs[i].Contains(P))
					{
						bDragCandidate = false;
						bDragging = false;
						DragSlot = INDEX_NONE;
						bPreviewDrag = false;
						U->SetInventoryTab((EExoInventoryTab)i);
						return FocusReply();
					}
				}

				for (int32 i = 0; i < Layout.ChipCount; ++i)
				{
					if (Layout.Chips[i].Contains(P))
					{
						if (Tab == EExoInventoryTab::Inventory)
						{
							InvFilter = i;
							InvScrollTarget = 0.f;
							InvScrollDisp = 0.f;
						}
						else if (Tab == EExoInventoryTab::Craft)
						{
							CraftFilter = (i == 0) ? FString() : Layout.ChipKeys[i];
							CraftScrollTarget = 0.f;
							CraftScrollDisp = 0.f;
						}
						else
						{
							BuildFilter = i;
							BuildScrollTarget = 0.f;
							BuildScrollDisp = 0.f;
						}
						bDragCandidate = false;
						bDragging = false;
						DragSlot = INDEX_NONE;
						return FocusReply();
					}
				}

				// Scrollbar: drag the thumb or jump on track click
				if (Layout.bScrollbar)
				{
					if (InflateRect(Layout.ScrollThumb, 5.f * Layout.S, 3.f * Layout.S).Contains(P))
					{
						ScrollDragMode = (int32)Tab + 1;
						ScrollDragStartY = (float)P.Y;
						ScrollDragStartTarget = ScrollTargetFor(Tab);
						return FocusReply().CaptureMouse(SharedThis(this));
					}
					if (InflateRect(Layout.ScrollTrack, 6.f * Layout.S, 0.f).Contains(P))
					{
						const float Range = Layout.ScrollTrack.H - Layout.ScrollThumb.H;
						if (Range > 0.5f)
						{
							const float NewVal = FMath::Clamp(((float)P.Y - Layout.ScrollTrack.Y - Layout.ScrollThumb.H * 0.5f) / Range, 0.f, 1.f) * Layout.MaxScroll;
							ScrollTargetFor(Tab) = NewVal;
							ScrollDispFor(Tab) = NewVal;
						}
						return FocusReply();
					}
				}

				if (Tab == EExoInventoryTab::Inventory)
				{
					const int32 Slot = HitSlot(P);
					if (Slot != INDEX_NONE)
					{
						SelectedSlot = Slot;
						const FExoItemStack Stack = GetSlotSafe(Inv, Slot);
						if (!Stack.IsEmpty())
						{
							if (MouseEvent.IsControlDown())
							{
								if (Inv && Stack.Count > 1)
								{
									Inv->RequestSplitSlot(Slot, -1);
								}
								return FocusReply();
							}
							if (MouseEvent.IsShiftDown())
							{
								if (Inv && FindHotbarCellForSlot(Inv, Slot) == INDEX_NONE)
								{
									const int32 Free = FindFreeHotbarCell(Inv);
									if (Free != INDEX_NONE)
									{
										Inv->RequestAssignHotbar(Free, Slot);
									}
								}
								return FocusReply();
							}
							DragSlot = Slot;
							DragStart = P;
							DragPos = P;
							bDragCandidate = true;
							bDragging = false;
							return FocusReply().CaptureMouse(SharedThis(this));
						}
					}
					return FocusReply();
				}

				if (Tab == EExoInventoryTab::Craft)
				{
					const int32 RowIdx = HitRecipeRow(P);
					if (RowIdx != INDEX_NONE)
					{
						SelectedRecipeId = CraftVisible[RowIdx]->Id;
					}
					if (Layout.bHasAction && Layout.ActionBtn.Contains(P))
					{
						TryCraftSelected();
					}
					return FocusReply();
				}

				// Build tab
				{
					const int32 RowIdx = HitBlockRow(P);
					if (RowIdx != INDEX_NONE && BuildVisible.IsValidIndex(RowIdx))
					{
						// Select the row immediately; moving beyond 6 px turns the press into a "drag block to hotbar" gesture
						// (a plain click without movement only selects, as before).
						SelectedBlockId = BuildVisible[RowIdx]->Id;
						BlockDragId = BuildVisible[RowIdx]->Id;
						BlockDragStart = P;
						BlockDragPos = P;
						bBlockDragCandidate = true;
						bBlockDragging = false;
						return FocusReply().CaptureMouse(SharedThis(this));
					}
					if (RowIdx != INDEX_NONE)
					{
						SelectedBlockId = BuildVisible[RowIdx]->Id;
					}
					if (InflateRect(Layout.PreviewCard, 4.f * Layout.S, 4.f * Layout.S).Contains(P))
					{
						bPreviewDrag = true;
						PreviewDragLast = P;
						return FocusReply().CaptureMouse(SharedThis(this));
					}
					if (Layout.bHasAction && Layout.ActionBtn.Contains(P))
					{
						TrySelectBuildBlock(U);
					}
					return FocusReply();
				}
			}

			if (Button == EKeys::RightMouseButton)
			{
				// Double right-click on a HUD hotbar cell clears it (the hotbar stays visible below the panel).
				const int32 HotSlot = HotbarSlotAt(P);
				if (HotSlot != INDEX_NONE)
				{
					bContextOpen = false;
					U->HandleHotbarRightClick(HotSlot);
					return FocusReply();
				}
				if (bContextOpen)
				{
					const int32 Hit = HitContext(P);
					if (Hit >= 0)
					{
						ExecuteContextItem(Hit);
					}
					bContextOpen = false;
					return FocusReply();
				}
				if (Tab == EExoInventoryTab::Inventory)
				{
					const int32 Slot = HitSlot(P);
					if (Slot != INDEX_NONE)
					{
						SelectedSlot = Slot;
						const FExoItemStack Stack = GetSlotSafe(Inv, Slot);
						if (!Stack.IsEmpty())
						{
							bContextOpen = true;
							ContextSlot = Slot;
							ContextPos = P;
							ComputeLayout(Size); // refresh context menu rects
						}
						return FocusReply();
					}
				}
				return FocusReply();
			}

			return FocusReply();
		}

		virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			// Slate delivers the second click of a rapid right double-click here (not to OnMouseButtonDown): route it
			// through the normal handler so the double-right-click hotbar clear and the context menu stay consistent.
			if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
			{
				return OnMouseButtonDown(MyGeometry, MouseEvent);
			}
			return FReply::Unhandled();
		}

		virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			const FVector2D P = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			LastMousePos = P;
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());

			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return HasMouseCapture() ? FReply::Handled().ReleaseMouseCapture() : FReply::Handled();
			}
			if (ScrollDragMode != 0)
			{
				ScrollDragMode = 0;
				return FReply::Handled().ReleaseMouseCapture();
			}
			if (bPreviewDrag)
			{
				bPreviewDrag = false;
				PreviewAutoResumeTime = FPlatformTime::Seconds() + 1.2;
				return FReply::Handled().ReleaseMouseCapture();
			}
			if (bBlockDragCandidate)
			{
				// Build tab: a block row press dragged onto the HUD hotbar pins the block to that cell.
				UExoInventoryComponent* Inv = GetInv();
				const FName BlockId = BlockDragId;
				const bool bWasDragging = bBlockDragging;
				bBlockDragCandidate = false;
				bBlockDragging = false;
				BlockDragId = NAME_None;
				if (bWasDragging && !BlockId.IsNone() && Inv)
				{
					const int32 HotSlot = HotbarSlotAt(P);
					if (HotSlot != INDEX_NONE)
					{
						Inv->RequestAssignBlockHotbar(HotSlot, BlockId);
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI: hotbar slot %d pinned to block '%s'."), HotSlot + 1, *BlockId.ToString());
					}
				}
				return FReply::Handled().ReleaseMouseCapture();
			}
			if (bDragCandidate)
			{
				UExoInventoryComponent* Inv = GetInv();
				const int32 From = DragSlot;
				const bool bWasDragging = bDragging;
				bDragCandidate = false;
				bDragging = false;
				DragSlot = INDEX_NONE;
				if (bWasDragging && From != INDEX_NONE && Inv && Layout.Tab == EExoInventoryTab::Inventory)
				{
					const int32 To = HitSlot(P);
					if (To != INDEX_NONE && To != From)
					{
						// Merge (same item id) or swap/move; the server decides and replicates the result.
						// Keep the selection on the stack the player dropped onto (source may become empty on merge).
						SelectedSlot = To;
						Inv->RequestMoveSlot(From, To);
					}
					else
					{
						// Dropped outside the inventory grid: a HUD hotbar cell binds this inventory stack to that cell.
						const int32 HotSlot = HotbarSlotAt(P);
						if (HotSlot != INDEX_NONE)
						{
							Inv->RequestAssignHotbar(HotSlot, From);
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: hotbar slot %d assigned to inventory slot %d."), HotSlot + 1, From);
						}
					}
				}
				return FReply::Handled().ReleaseMouseCapture();
			}
			return HasMouseCapture() ? FReply::Handled().ReleaseMouseCapture() : FocusReply();
		}

		virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			const FVector2D P = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			LastMousePos = P;
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());

			if (ScrollDragMode != 0)
			{
				const float DeltaY = (float)P.Y - ScrollDragStartY;
				const float Range = Layout.ScrollTrack.H - Layout.ScrollThumb.H;
				if (Range > 0.5f)
				{
					const EExoInventoryTab T = (EExoInventoryTab)(ScrollDragMode - 1);
					const float NewVal = FMath::Clamp(ScrollDragStartTarget + DeltaY * (Layout.MaxScroll / Range), 0.f, Layout.MaxScroll);
					ScrollTargetFor(T) = NewVal;
					ScrollDispFor(T) = NewVal;
				}
				return FReply::Handled();
			}
			if (bPreviewDrag)
			{
				const FVector2D D = P - PreviewDragLast;
				PreviewDragLast = P;
				PreviewYawDeg = FMath::Fmod(PreviewYawDeg + (float)D.X * 0.55f + 360.f, 360.f);
				PreviewPitchDeg = FMath::Clamp(PreviewPitchDeg + (float)D.Y * 0.45f, -75.f, 75.f);
				bPreviewDirty = true;
				return FReply::Handled();
			}
			if (bBlockDragCandidate)
			{
				if (!bBlockDragging && FVector2D::DistSquared(P, BlockDragStart) > FMath::Square(6.f * Layout.S))
				{
					bBlockDragging = true;
				}
				if (bBlockDragging)
				{
					BlockDragPos = P;
				}
				return FReply::Handled();
			}
			if (bDragCandidate)
			{
				if (!bDragging && FVector2D::DistSquared(P, DragStart) > FMath::Square(6.f * Layout.S))
				{
					bDragging = true;
				}
				if (bDragging)
				{
					DragPos = P;
				}
				return FReply::Handled();
			}
			return HasMouseCapture() ? FReply::Handled() : FReply::Unhandled();
		}

		virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override
		{
			if (!HasMouseCapture())
			{
				bMouseInside = false;
			}
		}

		virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U)
			{
				return FReply::Unhandled();
			}
			const FVector2D Size = MyGeometry.GetLocalSize();
			const FVector2D P = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			LastMousePos = P;
			bMouseInside = true;
			ComputeLayout(Size);
			if (bContextOpen)
			{
				bContextOpen = false;
				return FReply::Handled();
			}
			if (!Layout.Panel.Contains(P))
			{
				return FReply::Unhandled();
			}
			const float Wheel = MouseEvent.GetWheelDelta();
			if (FMath::Abs(Wheel) < 0.001f || Layout.MaxScroll <= 0.f)
			{
				return FReply::Handled();
			}
			const EExoInventoryTab T = Layout.Tab;
			const float Step = -Wheel * Layout.RowStride;
			ScrollTargetFor(T) = FMath::Clamp(ScrollTargetFor(T) + Step, 0.f, Layout.MaxScroll);
			return FReply::Handled();
		}

		virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U)
			{
				return FReply::Unhandled();
			}
			const FKey Key = InKeyEvent.GetKey();
			if (Key == EKeys::Escape)
			{
				U->OnEscape();
				return FReply::Handled();
			}
			if (Key == EKeys::I || Key == EKeys::E)
			{
				// E toggles the inventory exactly like I (the controller binds both keys to HandleUIToggleInventory).
				U->OnGameKey_Inventory();
				return FReply::Handled();
			}
			if (Key == EKeys::B)
			{
				U->OnGameKey_Build();
				return FReply::Handled();
			}
			if (Key == EKeys::Tab)
			{
				return FReply::Handled(); // Tab never leaks out of the inventory window
			}
			if (Key == EKeys::Delete)
			{
				UExoInventoryComponent* Inv = GetInv();
				if (Inv && SelectedSlot >= 0 && SelectedSlot < UExoInventoryComponent::NumSlots)
				{
					if (!GetSlotSafe(Inv, SelectedSlot).IsEmpty())
					{
						Inv->RequestDropSlot(SelectedSlot, -1);
					}
				}
				return FReply::Handled();
			}
			if (Key == EKeys::Enter || Key == EKeys::SpaceBar)
			{
				ComputeLayout(MyGeometry.GetLocalSize());
				if (Layout.Tab == EExoInventoryTab::Craft)
				{
					TryCraftSelected();
				}
				else if (Layout.Tab == EExoInventoryTab::Build)
				{
					TrySelectBuildBlock(U);
				}
				return FReply::Handled();
			}
			return FReply::Handled();
		}

	private:
		// ------------------------------------------------------------------------------------------------------------
		// Accessors
		// ------------------------------------------------------------------------------------------------------------
		AExoPlayerController* GetPC() const
		{
			UExoUISubsystem* U = UI.Get();
			return U ? U->GetExoPC() : nullptr;
		}

		UExoInventoryComponent* GetInv() const
		{
			AExoPlayerController* PC = GetPC();
			return PC ? PC->GetInventory() : nullptr;
		}

		FExoItemStack GetSlotSafe(const UExoInventoryComponent* Inv, int32 Idx) const
		{
			if (!Inv || Idx < 0)
			{
				return FExoItemStack();
			}
			const TArray<FExoItemStack>& Slots = Inv->GetSlots();
			return Slots.IsValidIndex(Idx) ? Slots[Idx] : FExoItemStack();
		}

		int32 FindHotbarCellForSlot(const UExoInventoryComponent* Inv, int32 SlotIdx) const
		{
			if (!Inv || SlotIdx < 0)
			{
				return INDEX_NONE;
			}
			for (int32 i = 0; i < UExoInventoryComponent::NumHotbar; ++i)
			{
				if (Inv->GetHotbarSlot(i) == SlotIdx)
				{
					return i;
				}
			}
			return INDEX_NONE;
		}

		bool CanAffordCost(const UExoInventoryComponent* Inv, const TArray<FExoCraftIngredient>& Cost) const
		{
			if (!Inv)
			{
				return false;
			}
			for (const FExoCraftIngredient& C : Cost)
			{
				if (Inv->CountItem(C.ItemId) < FMath::Max(1, C.Count))
				{
					return false;
				}
			}
			return true;
		}

		/**
		 * Stage 5 frame placement rule (mirrors UExoBuildComponent's validity check): placing a frame consumes 1 unit of the
		 * first ingredient, and the build component accepts the placement when the player owns at least 1 unit of ANY
		 * ingredient of CostBig or CostSmall. The Build tab enables "Select" under the same rule.
		 */
		bool CanPlaceFrame(const UExoInventoryComponent* Inv, const FExoBlockDef& B) const
		{
			if (!Inv)
			{
				return false;
			}
			auto CanAny = [Inv](const TArray<FExoCraftIngredient>& Cost) -> bool
			{
				for (const FExoCraftIngredient& C : Cost)
				{
					if (C.Count > 0 && Inv->CountItem(C.ItemId) >= 1)
					{
						return true;
					}
				}
				return false;
			};
			return CanAny(ExoBlocks::CostFor(B, 0)) || CanAny(ExoBlocks::CostFor(B, 1));
		}

		FReply FocusReply()
		{
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
		}

		void BindInventory(UExoInventoryComponent* Inv) const
		{
			UExoInventoryComponent* Old = BoundInv.Get();
			if (Old == Inv)
			{
				return;
			}
			if (Old)
			{
				Old->OnInventoryChanged.RemoveAll(this);
				Old->OnHotbarChanged.RemoveAll(this);
			}
			BoundInv = Inv;
			if (Inv)
			{
				Inv->OnInventoryChanged.AddRaw(const_cast<SExoInventory*>(this), &SExoInventory::HandleInventoryChanged);
				Inv->OnHotbarChanged.AddRaw(const_cast<SExoInventory*>(this), &SExoInventory::HandleHotbarChanged);
			}
		}

		float& ScrollTargetFor(EExoInventoryTab T)
		{
			if (T == EExoInventoryTab::Craft) { return CraftScrollTarget; }
			if (T == EExoInventoryTab::Build) { return BuildScrollTarget; }
			return InvScrollTarget;
		}

		float& ScrollDispFor(EExoInventoryTab T)
		{
			if (T == EExoInventoryTab::Craft) { return CraftScrollDisp; }
			if (T == EExoInventoryTab::Build) { return BuildScrollDisp; }
			return InvScrollDisp;
		}

		const FExoCraftRecipe* SelectedRecipe() const
		{
			for (const FExoCraftRecipe* R : CraftVisible)
			{
				if (R->Id == SelectedRecipeId)
				{
					return R;
				}
			}
			return CraftVisible.Num() > 0 ? CraftVisible[0] : nullptr;
		}

		const FExoBlockDef* SelectedBlock() const
		{
			for (const FExoBlockDef* B : BuildVisible)
			{
				if (B->Id == SelectedBlockId)
				{
					return B;
				}
			}
			return BuildVisible.Num() > 0 ? BuildVisible[0] : nullptr;
		}

		void TryCraftSelected()
		{
			UExoInventoryComponent* Inv = GetInv();
			const FExoCraftRecipe* R = SelectedRecipe();
			if (Inv && R && Inv->CanCraft(*R, 1))
			{
				Inv->RequestCraft(R->Id, 1);
				CraftFlashTime = FPlatformTime::Seconds();
				CraftFlashRecipe = R->Id;
			}
		}

		void TrySelectBuildBlock(UExoUISubsystem* U)
		{
			UExoInventoryComponent* Inv = GetInv();
			const FExoBlockDef* B = SelectedBlock();
			if (!U || !Inv || !B || !CanPlaceFrame(Inv, *B))
			{
				return;
			}
			if (AExoPlayerController* PC = U->GetExoPC())
			{
				if (UExoBuildComponent* BS = PC->GetBuildSystem())
				{
					bContextOpen = false;
					bDragCandidate = false;
					bDragging = false;
					bPreviewDrag = false;
					BS->EnterBuildMode(B->Id);
					U->CloseInventory();
				}
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Layout + hit-testing
		// ------------------------------------------------------------------------------------------------------------
		void ComputeLayout(const FVector2D& Size) const
		{
			ExoItems::EnsureInit();
			ExoBlocks::EnsureInit();

			FInvLayout& L = Layout;
			L = FInvLayout();
			L.LocalSize = Size;
			const float S = ExoUI::Scale(Size);
			L.S = S;
			LayoutSize = Size;
			// HUD hotbar rectangles (shared layout with SExoHud) for drag & drop / right-click while a modal is open.
			ExoUI::HotbarSlotRects(Size, HotbarRects);

			const float Margin = 24.f * S;
			const float PW = FMath::Min(740.f * S, FMath::Max(240.f * S, (float)Size.X - Margin * 2.f));
			const float PH = FMath::Min(600.f * S, FMath::Max(240.f * S, (float)Size.Y - Margin * 2.f));
			float PX = (float)Size.X - Margin - PW;
			if (Size.X < 1220.f * S)
			{
				PX = ((float)Size.X - PW) * 0.5f; // narrow aspect: centered
			}
			const float PY = ((float)Size.Y - PH) * 0.5f;
			L.Panel = FRect(PX, PY, PW, PH);

			const float PadX = 22.f * S;
			const float LX = PX + PadX;
			const float RX = PX + PW - PadX;
			L.LX = LX;
			L.RX = RX;
			L.InnerW = RX - LX;

			L.HeaderIconSize = 22.f * S;
			L.HeaderIconCenter = FVector2D(LX + 11.f * S, PY + 33.f * S);
			L.HeaderTitlePos = FVector2D(LX + 32.f * S, PY + 33.f * S);
			L.CloseBtn = FRect(RX - 32.f * S, PY + 17.f * S, 32.f * S, 32.f * S);

			// Tabs
			L.TabsY = PY + 62.f * S;
			L.TabsH = 34.f * S;
			float TX = LX;
			for (int32 i = 0; i < 3; ++i)
			{
				const FString Label = ExoLoc::Tr(GTabRu[i], GTabEn[i]);
				const float TW = FMath::Max(56.f * S, (float)ExoUI::MeasureText(Label, 14.f * S, true).X + 32.f * S);
				L.Tabs[i] = FRect(TX, L.TabsY, TW, L.TabsH);
				TX += TW + 6.f * S;
			}
			L.SeparatorY = PY + 100.f * S;
			L.ContentTop = PY + 112.f * S;
			L.FooterSepY = PY + PH - 46.f * S;
			L.FooterCenterY = PY + PH - 24.f * S;
			L.ChipsRow = FRect(LX, L.ContentTop, L.InnerW, 28.f * S);

			const float ColsTop = PY + 150.f * S;
			const float ColsBottom = L.FooterSepY - 10.f * S;
			L.ColsTop = ColsTop;
			L.ColsBottom = ColsBottom;
			L.ColsH = FMath::Max(60.f * S, ColsBottom - ColsTop);

			if (L.InnerW >= 620.f * S)
			{
				// Stage 5 Build tab: slightly narrower list, wider details pane (both grid costs + 3D preview).
				L.LeftW = 404.f * S;
				L.Details = FRect(LX + 420.f * S, ColsTop, FMath::Max(60.f * S, RX - (LX + 420.f * S)), L.ColsH);
			}
			else
			{
				L.LeftW = FMath::Max(100.f * S, L.InnerW * 0.60f);
				L.Details = FRect(LX + L.LeftW + 24.f * S, ColsTop, FMath::Max(60.f * S, L.InnerW - L.LeftW - 24.f * S), L.ColsH);
			}

			UExoUISubsystem* U = UI.Get();
			EExoInventoryTab Tab = EExoInventoryTab::Inventory;
			if (U)
			{
				Tab = (EExoInventoryTab)FMath::Clamp((int32)U->GetInventoryTab(), 0, 2);
			}
			L.Tab = Tab;
			UExoInventoryComponent* Inv = GetInv();

			// ---- filter chips -------------------------------------------------------------------------------
			L.ChipLabels.Reset();
			L.ChipKeys.Reset();
			L.ChipLabels.Add(EXOLOC("Все", "All"));
			L.ChipKeys.Add(FString());
			if (Tab == EExoInventoryTab::Inventory)
			{
				L.ChipLabels.Add(EXOLOC("Ресурсы", "Resources")); L.ChipKeys.Add(FString());
				L.ChipLabels.Add(EXOLOC("Руды", "Ores")); L.ChipKeys.Add(FString());
				L.ChipLabels.Add(EXOLOC("Компоненты", "Components")); L.ChipKeys.Add(FString());
				L.ChipLabels.Add(EXOLOC("Инструменты", "Tools")); L.ChipKeys.Add(FString());
				L.ChipLabels.Add(EXOLOC("Прочее", "Misc")); L.ChipKeys.Add(FString());
			}
			else if (Tab == EExoInventoryTab::Craft)
			{
				for (const FExoCraftRecipe& R : ExoItems::Recipes())
				{
					if (!R.Category.IsEmpty() && !L.ChipKeys.Contains(R.Category))
					{
						L.ChipKeys.Add(R.Category);
						L.ChipLabels.Add(RecipeCategoryLabelDisp(R));
					}
				}
			}
			else
			{
				// Stage 5.3 / 5.6: every block category from the registry enum (Construction, Storage, Production, Energy, Control, Movement).
				for (int32 i = 0; i <= (int32)EExoBlockCategory::Movement; ++i)
				{
					L.ChipLabels.Add(BlockCategoryLabelDisp((EExoBlockCategory)i));
					L.ChipKeys.Add(FString());
				}
			}
			L.ChipCount = L.ChipLabels.Num();
			{
				float PadC = 11.f * S;
				float GapC = 6.f * S;
				for (int32 Pass = 0; Pass < 2; ++Pass)
				{
					float CX = LX;
					for (int32 i = 0; i < L.ChipCount; ++i)
					{
						const float CW = (float)ExoUI::MeasureText(L.ChipLabels[i], 12.f * S, false).X + PadC * 2.f;
						L.Chips[i] = FRect(CX, L.ChipsRow.Y, CW, L.ChipsRow.H);
						CX += CW + GapC;
					}
					if (L.ChipCount == 0 || L.Chips[L.ChipCount - 1].R() <= RX || Pass == 1)
					{
						break;
					}
					PadC = 6.f * S;
					GapC = 4.f * S;
				}
			}

			InvVisibleSlots.Reset();
			CraftVisible.Reset();
			BuildVisible.Reset();
			L.MaxScroll = 0.f;
			L.bScrollbar = false;

			auto SetupScrollbar = [&](float Disp)
			{
				L.bScrollbar = L.MaxScroll > 0.5f;
				if (!L.bScrollbar)
				{
					return;
				}
				const float TrackX = LX + L.LeftW + 7.f * S;
				const float TrackW = 5.f * S;
				L.ScrollTrack = FRect(TrackX, L.LeftView.Y, TrackW, L.LeftView.H);
				const float ContentH = L.LeftView.H + L.MaxScroll;
				const float ThumbH = FMath::Clamp(L.LeftView.H * L.LeftView.H / FMath::Max(ContentH, 1.f), 28.f * S, L.LeftView.H);
				const float ThumbY = L.LeftView.Y + (L.LeftView.H - ThumbH) * (Disp / FMath::Max(L.MaxScroll, 1.f));
				L.ScrollThumb = FRect(TrackX, ThumbY, TrackW, ThumbH);
			};

			if (Tab == EExoInventoryTab::Inventory)
			{
				InvFilter = FMath::Clamp(InvFilter, 0, 5);
				const TArray<FExoItemStack>& Slots = Inv ? Inv->GetSlots() : GEmptySlots;
				if (InvFilter == 0)
				{
					for (int32 i = 0; i < UExoInventoryComponent::NumSlots; ++i)
					{
						InvVisibleSlots.Add(i);
					}
				}
				else
				{
					const EExoItemCategory Cat = (EExoItemCategory)(InvFilter - 1);
					for (int32 i = 0; i < UExoInventoryComponent::NumSlots; ++i)
					{
						if (Slots.IsValidIndex(i) && !Slots[i].IsEmpty())
						{
							const FExoItemDef* Def = ExoItems::Find(Slots[i].ItemId);
							if (Def && Def->Category == Cat)
							{
								InvVisibleSlots.Add(i);
							}
						}
					}
				}
				const float Cell = 64.f * S;
				const float Gap = 8.f * S;
				L.RowH = Cell;
				L.RowStride = Cell + Gap;
				const float ViewH = FMath::Min(5.f * Cell + 4.f * Gap, L.ColsH);
				L.LeftView = FRect(LX, ColsTop + FMath::Max(0.f, (L.ColsH - ViewH) * 0.5f), L.LeftW, ViewH);
				const int32 NumRows = FMath::Max(1, FMath::DivideAndRoundUp(FMath::Max(1, InvVisibleSlots.Num()), 6));
				const float ContentH = NumRows * L.RowStride - Gap;
				L.MaxScroll = FMath::Max(0.f, ContentH - L.LeftView.H);
				InvScrollTarget = FMath::Clamp(InvScrollTarget, 0.f, L.MaxScroll);
				InvScrollDisp = FMath::Clamp(InvScrollDisp, 0.f, L.MaxScroll);
				SetupScrollbar(InvScrollDisp);
			}
			else if (Tab == EExoInventoryTab::Craft)
			{
				for (const FExoCraftRecipe& R : ExoItems::Recipes())
				{
					if (CraftFilter.IsEmpty() || R.Category == CraftFilter)
					{
						CraftVisible.Add(&R);
					}
				}
				if (!CraftFilter.IsEmpty() && !L.ChipKeys.Contains(CraftFilter))
				{
					CraftFilter.Reset();
					CraftVisible.Reset();
					for (const FExoCraftRecipe& R : ExoItems::Recipes())
					{
						CraftVisible.Add(&R);
					}
				}
				bool bFound = false;
				for (const FExoCraftRecipe* R : CraftVisible)
				{
					if (R->Id == SelectedRecipeId)
					{
						bFound = true;
						break;
					}
				}
				if (!bFound)
				{
					SelectedRecipeId = CraftVisible.Num() > 0 ? CraftVisible[0]->Id : NAME_None;
				}
				const float RowH = 44.f * S;
				const float Gap = 6.f * S;
				L.RowH = RowH;
				L.RowStride = RowH + Gap;
				L.LeftView = FRect(LX, ColsTop, L.LeftW, L.ColsH);
				L.MaxScroll = FMath::Max(0.f, CraftVisible.Num() * L.RowStride - Gap - L.LeftView.H);
				CraftScrollTarget = FMath::Clamp(CraftScrollTarget, 0.f, L.MaxScroll);
				CraftScrollDisp = FMath::Clamp(CraftScrollDisp, 0.f, L.MaxScroll);
				SetupScrollbar(CraftScrollDisp);
				L.bHasAction = true;
				L.ActionBtn = FRect(L.Details.X + 12.f * S, L.Details.B() - 48.f * S, L.Details.W - 24.f * S, 36.f * S);
			}
			else
			{
				// Stage 5.3 / 5.6: all placeable blocks from the unified ExoBlocks registry, filtered by purpose category
				// (0 = all, 1 = Construction, 2 = Storage, 3 = Production, 4 = Energy, 5 = Control, 6 = Movement).
				BuildFilter = FMath::Clamp(BuildFilter, 0, (int32)EExoBlockCategory::Movement + 1);
				if (GQABuildFilterOverride >= 0)
				{
					BuildFilter = FMath::Clamp(GQABuildFilterOverride, 0, (int32)EExoBlockCategory::Movement + 1);
				}
				if (!GQABuildSelectOverride.IsEmpty())
				{
					SelectedBlockId = FName(*GQABuildSelectOverride);
				}
				for (const FExoBlockDef& B : ExoBlocks::All())
				{
					if (BuildFilter == 0 || (int32)B.Category == BuildFilter - 1)
					{
						BuildVisible.Add(&B);
					}
				}
				bool bFound = false;
				for (const FExoBlockDef* B : BuildVisible)
				{
					if (B->Id == SelectedBlockId)
					{
						bFound = true;
						break;
					}
				}
				if (!bFound)
				{
					SelectedBlockId = BuildVisible.Num() > 0 ? BuildVisible[0]->Id : NAME_None;
				}
				const float RowH = 50.f * S;
				const float Gap = 6.f * S;
				L.RowH = RowH;
				L.RowStride = RowH + Gap;
				L.LeftView = FRect(LX, ColsTop, L.LeftW, L.ColsH);
				L.MaxScroll = FMath::Max(0.f, BuildVisible.Num() * L.RowStride - Gap - L.LeftView.H);
				BuildScrollTarget = FMath::Clamp(BuildScrollTarget, 0.f, L.MaxScroll);
				BuildScrollDisp = FMath::Clamp(BuildScrollDisp, 0.f, L.MaxScroll);
				SetupScrollbar(BuildScrollDisp);
				L.bHasAction = true;
				L.ActionBtn = FRect(L.Details.X + 12.f * S, L.Details.B() - 48.f * S, L.Details.W - 24.f * S, 36.f * S);
				// Stage 5: compact preview thumbnail (top-left) next to the name / footprint lines so both grid costs fit.
				const float PS = FMath::Min(96.f * S, FMath::Max(40.f * S, L.Details.W - 24.f * S));
				L.PreviewCard = FRect(L.Details.X + 12.f * S, L.Details.Y + 10.f * S, PS, PS);
			}

			// ---- context menu rects ---------------------------------------------------------------------------
			L.ContextCount = 0;
			if (bContextOpen)
			{
				// Optional leading "Eat" entry for edible items (berries / mushrooms) shifts the other entries by one.
				const bool bEdible = ExoItems::IsEdible(GetSlotSafe(GetInv(), ContextSlot).ItemId);
				const int32 NumTop = bEdible ? 3 : 2; // [Eat] + Drop + Split
				const float ItemH = 26.f * S;
				const float Pad = 6.f * S;
				const float SepH = 7.f * S;
				const float CW = 192.f * S;
				const float TotalH = Pad * 2.f + ItemH * (float)(NumTop + 8) + SepH;
				const float CX = FMath::Clamp((float)ContextPos.X, 6.f, FMath::Max(6.f, (float)Size.X - CW - 6.f));
				const float CY = FMath::Clamp((float)ContextPos.Y, 6.f, FMath::Max(6.f, (float)Size.Y - TotalH - 6.f));
				L.ContextMenu = FRect(CX, CY, CW, TotalH);
				float IY = CY + Pad;
				for (int32 i = 0; i < NumTop; ++i)
				{
					L.ContextItems[i] = FRect(CX + 4.f * S, IY, CW - 8.f * S, ItemH);
					IY += ItemH;
				}
				L.ContextSeparatorY = IY + SepH * 0.5f;
				IY += SepH;
				for (int32 i = 0; i < 8; ++i)
				{
					L.ContextItems[NumTop + i] = FRect(CX + 4.f * S, IY, CW - 8.f * S, ItemH);
					IY += ItemH;
				}
				L.ContextCount = NumTop + 8;
			}
		}

		int32 HitTab(const FVector2D& P) const
		{
			for (int32 i = 0; i < 3; ++i)
			{
				if (Layout.Tabs[i].Contains(P))
				{
					return i;
				}
			}
			return INDEX_NONE;
		}

		int32 HitChip(const FVector2D& P) const
		{
			for (int32 i = 0; i < Layout.ChipCount; ++i)
			{
				if (Layout.Chips[i].Contains(P))
				{
					return i;
				}
			}
			return INDEX_NONE;
		}

		/** Returns the real inventory slot index under P (visible part of the grid only). */
		int32 HitSlot(const FVector2D& P) const
		{
			const FInvLayout& L = Layout;
			if (!L.LeftView.Contains(P) || InvVisibleSlots.Num() == 0)
			{
				return INDEX_NONE;
			}
			const float RelX = (float)P.X - L.LeftView.X;
			const float RelY = (float)P.Y - L.LeftView.Y + InvScrollDisp;
			const float Stride = L.RowStride;
			if (Stride <= 0.01f)
			{
				return INDEX_NONE;
			}
			const int32 Col = FMath::FloorToInt(RelX / Stride);
			const int32 Row = FMath::FloorToInt(RelY / Stride);
			if (Col < 0 || Col >= 6 || Row < 0)
			{
				return INDEX_NONE;
			}
			if (RelX - Col * Stride > L.RowH || RelY - Row * Stride > L.RowH)
			{
				return INDEX_NONE;
			}
			const int32 DispIdx = Row * 6 + Col;
			return InvVisibleSlots.IsValidIndex(DispIdx) ? InvVisibleSlots[DispIdx] : INDEX_NONE;
		}

		int32 HitListRow(const FRect& View, float RowH, float Stride, float Scroll, int32 Count, const FVector2D& P) const
		{
			if (!View.Contains(P) || Count <= 0 || Stride <= 0.01f)
			{
				return INDEX_NONE;
			}
			const float Rel = (float)P.Y - View.Y + Scroll;
			const int32 Row = FMath::FloorToInt(Rel / Stride);
			if (Row < 0 || Row >= Count)
			{
				return INDEX_NONE;
			}
			if (Rel - Row * Stride > RowH)
			{
				return INDEX_NONE;
			}
			return Row;
		}

		int32 HitRecipeRow(const FVector2D& P) const
		{
			return HitListRow(Layout.LeftView, Layout.RowH, Layout.RowStride, CraftScrollDisp, CraftVisible.Num(), P);
		}

		int32 HitBlockRow(const FVector2D& P) const
		{
			return HitListRow(Layout.LeftView, Layout.RowH, Layout.RowStride, BuildScrollDisp, BuildVisible.Num(), P);
		}

		/** HUD hotbar cell under P (shared layout with SExoHud), INDEX_NONE when outside every cell. */
		int32 HotbarSlotAt(const FVector2D& P) const
		{
			for (int32 i = 0; i < ExoUI::HotbarNumSlots; ++i)
			{
				if (P.X >= HotbarRects[i].Min.X && P.X < HotbarRects[i].Max.X && P.Y >= HotbarRects[i].Min.Y && P.Y < HotbarRects[i].Max.Y)
				{
					return i;
				}
			}
			return INDEX_NONE;
		}

		/** -1 = outside the popup, >= 0 = entry index. */
		int32 HitContext(const FVector2D& P) const
		{
			if (!bContextOpen || Layout.ContextCount <= 0 || !Layout.ContextMenu.Contains(P))
			{
				return -1;
			}
			for (int32 i = 0; i < Layout.ContextCount; ++i)
			{
				if (Layout.ContextItems[i].Contains(P))
				{
					return i;
				}
			}
			return -1;
		}

		void ExecuteContextItem(int32 Hit)
		{
			UExoInventoryComponent* Inv = GetInv();
			const int32 Slot = ContextSlot;
			bContextOpen = false;
			if (!Inv || Slot < 0 || Slot >= UExoInventoryComponent::NumSlots)
			{
				return;
			}
			const FExoItemStack Stack = GetSlotSafe(Inv, Slot);
			if (Stack.IsEmpty())
			{
				return;
			}
			// Edible items (berries, mushrooms): entry 0 = "Eat" (server consumes 1 item and restores stats).
			const bool bEdible = ExoItems::IsEdible(Stack.ItemId);
			if (bEdible && Hit == 0)
			{
				SelectedSlot = Slot;
				if (AExoPlayerController* PC = GetPC())
				{
					if (UExoProfileComponent* Profile = PC->GetProfile())
					{
						Profile->RequestEat(Stack.ItemId);
					}
				}
				return;
			}
			const int32 H = Hit - (bEdible ? 1 : 0);
			if (H == 0)
			{
				SelectedSlot = Slot;
				Inv->RequestDropSlot(Slot, -1);
			}
			else if (H == 1)
			{
				if (Stack.Count > 1)
				{
					Inv->RequestSplitSlot(Slot, -1);
				}
			}
			else if (H >= 2 && H <= 9)
			{
				const int32 Cell = H - 2;
				if (Cell >= 0 && Cell < UExoInventoryComponent::NumHotbar)
				{
					Inv->RequestAssignHotbar(Cell, Slot);
				}
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Shared painting
		// ------------------------------------------------------------------------------------------------------------
		int32 GetActiveChipIndex() const
		{
			const FInvLayout& L = Layout;
			if (L.Tab == EExoInventoryTab::Inventory)
			{
				return FMath::Clamp(InvFilter, 0, FMath::Max(0, L.ChipCount - 1));
			}
			if (L.Tab == EExoInventoryTab::Craft)
			{
				if (CraftFilter.IsEmpty())
				{
					return 0;
				}
				const int32 Idx = L.ChipKeys.IndexOfByKey(CraftFilter);
				return Idx == INDEX_NONE ? 0 : Idx;
			}
			return FMath::Clamp(BuildFilter, 0, FMath::Max(0, L.ChipCount - 1));
		}

		void PaintChips(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float Alpha, int32 ActiveIdx) const
		{
			const FInvLayout& L = Layout;
			const bool bInRow = bMouseInside && L.ChipsRow.Contains(LastMousePos);
			for (int32 i = 0; i < L.ChipCount; ++i)
			{
				const FRect& C = L.Chips[i];
				const bool bActive = (i == ActiveIdx);
				const bool bHover = bInRow && C.Contains(LastMousePos);
				FLinearColor Fill;
				FLinearColor Border;
				FLinearColor TextCol;
				if (bActive)
				{
					Fill = WithA(FLinearColor(1.f, 0.43f, 0.06f, 0.20f), Alpha);
					Border = WithA(ExoUI::ColAccent, Alpha);
					TextCol = WithA(ExoUI::ColAccentHi, Alpha);
				}
				else
				{
					Fill = WithA(bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot, Alpha * (bHover ? 0.95f : 0.62f));
					Border = WithA(bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder, Alpha);
					TextCol = WithA(bHover ? ExoUI::ColText : ExoUI::ColTextDim, Alpha);
				}
				ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(C.X, C.Y), FVector2D(C.W, C.H), C.H * 0.5f, Fill, Border, 1.f * S);
				DrawTextC(Out, Layer + 1, Geo, C.X + C.W * 0.5f, C.Y + C.H * 0.5f, L.ChipLabels[i], 12.f * S, TextCol, bActive, 0.5f);
			}
		}

		void PaintScrollbar(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float Alpha, float Disp) const
		{
			const FInvLayout& L = Layout;
			if (!L.bScrollbar)
			{
				return;
			}
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(L.ScrollTrack.X, L.ScrollTrack.Y), FVector2D(L.ScrollTrack.W, L.ScrollTrack.H), L.ScrollTrack.W * 0.5f, WithA(FLinearColor(1.f, 1.f, 1.f, 0.05f), Alpha));
			const bool bHover = bMouseInside && InflateRect(L.ScrollThumb, 4.f * S, 2.f * S).Contains(LastMousePos);
			const bool bActive = ScrollDragMode == (int32)L.Tab + 1;
			ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(L.ScrollThumb.X, L.ScrollThumb.Y), FVector2D(L.ScrollThumb.W, L.ScrollThumb.H), L.ScrollThumb.W * 0.5f,
				WithA((bHover || bActive) ? ExoUI::ColAccent : ExoUI::ColBorderHi, Alpha));
		}

		void DrawMetaRow(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float LeftX, float RightX, float CenterY, float S, float Alpha, const FString& Label, const FString& Value, const FLinearColor& ValueColor) const
		{
			DrawTextC(Out, Layer, Geo, LeftX, CenterY, Label, 11.5f * S, WithA(ExoUI::ColTextDim, Alpha), false, 0.0f);
			DrawTextC(Out, Layer, Geo, RightX, CenterY, Value, 11.5f * S, WithA(ValueColor, Alpha), true, 1.0f);
		}

		void PaintDetailsCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float Alpha) const
		{
			const FRect& D = Layout.Details;
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(D.X, D.Y), FVector2D(D.W, D.H), 10.f * S,
				WithA(FLinearColor(0.075f, 0.084f, 0.102f, 0.72f), Alpha), WithA(ExoUI::ColBorder, Alpha), 1.f * S);
		}

		void PaintPlaceholder(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float Alpha, FName IconId, const FString& Text) const
		{
			const FRect& D = Layout.Details;
			const FVector2D C = D.Center();
			ExoUI::DrawIcon(Out, Layer, Geo, FVector2D(C.X, C.Y - 26.f * S), 38.f * S, IconId, WithA(ExoUI::ColTextFaint, Alpha), 1.6f);
			DrawTextC(Out, Layer, Geo, C.X, C.Y + 22.f * S, Text, 13.f * S, WithA(ExoUI::ColTextDim, Alpha), false, 0.5f);
		}

		void PaintActionButton(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float Alpha, const FString& Label, bool bEnabled) const
		{
			const FRect& B = Layout.ActionBtn;
			const bool bHover = bMouseInside && bEnabled && B.Contains(LastMousePos);
			const FLinearColor Fill = bEnabled
				? (bHover ? WithA(ExoUI::ColAccentHi, Alpha) : WithA(ExoUI::ColAccent, Alpha))
				: WithA(FLinearColor(0.105f, 0.115f, 0.135f, 0.90f), Alpha);
			const FLinearColor Border = bEnabled ? FLinearColor(0.f, 0.f, 0.f, 0.f) : WithA(ExoUI::ColBorder, Alpha);
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(B.X, B.Y), FVector2D(B.W, B.H), 9.f * S, Fill, Border, 1.f * S);
			DrawTextC(Out, Layer + 1, Geo, B.X + B.W * 0.5f, B.Y + B.H * 0.5f, Label, 14.f * S, bEnabled ? WithA(ExoUI::ColText, Alpha) : WithA(ExoUI::ColTextFaint, Alpha), true, 0.5f);
		}

		// ------------------------------------------------------------------------------------------------------------
		// TAB 1 — Inventory
		// ------------------------------------------------------------------------------------------------------------
		void PaintItemDetails(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float Alpha) const
		{
			const FInvLayout& L = Layout;
			const FRect& D = L.Details;
			PaintDetailsCard(Out, Layer, Geo, S, Alpha);

			UExoInventoryComponent* Inv = GetInv();
			const FExoItemStack Stack = GetSlotSafe(Inv, SelectedSlot);
			const FExoItemDef* Def = Stack.IsEmpty() ? nullptr : ExoItems::Find(Stack.ItemId);
			if (!Def)
			{
				PaintPlaceholder(Out, Layer + 1, Geo, S, Alpha, FName(TEXT("bag")), EXOLOC("Выберите предмет", "Select an item"));
				return;
			}

			const float Pad = 16.f * S;
			const float InnerW = D.W - Pad * 2.f;
			const float CX = D.X + D.W * 0.5f;
			const float IconCY = D.Y + 68.f * S;

			ExoUI::DrawCircle(Out, Layer + 1, Geo, FVector2D(CX, IconCY), 50.f * S, WithA(FLinearColor(1.f, 1.f, 1.f, 0.035f), Alpha));
			ExoUI::DrawItemIcon(Out, Layer + 2, Geo, FVector2D(CX, IconCY), 96.f * S, Def->IconId, Def->Tint, Alpha);

			const float NameY = D.Y + 126.f * S;
			const FString Name = ExoItems::DisplayName(Def->Id);
			ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(D.X + Pad, NameY), ExoUI::Ellipsize(Name, 16.f * S, true, InnerW), 16.f * S, WithA(ExoUI::ColText, Alpha), true);
			ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(D.X + Pad, NameY + 23.f * S), ItemCategoryLabel(Def->Category), 11.f * S, WithA(ExoUI::ColAccent, Alpha), false);

			FString Desc = ExoItems::Description(Def->Id);
			if (Desc.IsEmpty())
			{
				Desc = Def->Description;
			}
			TArray<FString> Lines;
			WrapText(Desc, 11.5f * S, false, InnerW, 6, Lines);
			float TY = NameY + 44.f * S;
			for (const FString& Line : Lines)
			{
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(D.X + Pad, TY), Line, 11.5f * S, WithA(ExoUI::ColTextDim, Alpha), false);
				TY += 15.5f * S;
			}

			// Metadata rows anchored to the bottom of the card
			struct FMetaRow { FString Label; FString Value; FLinearColor Color; };
			TArray<FMetaRow, TInlineAllocator<3>> Rows;
			const float Mass = FMath::Max(Def->MassKg, 0.f) * FMath::Max(Stack.Count, 1);
			const FString Kg = EXOLOC("кг", "kg");
			Rows.Add({ EXOLOC("Масса:", "Mass:"), FString::Printf(TEXT("%s %s"), *FormatNum(Mass), *Kg), ExoUI::ColText });
			Rows.Add({ EXOLOC("Количество:", "Count:"), FString::Printf(TEXT("×%d"), Stack.Count), ExoUI::ColText });
			const int32 HotCell = FindHotbarCellForSlot(Inv, SelectedSlot);
			if (HotCell != INDEX_NONE)
			{
				Rows.Add({ EXOLOC("Ячейка:", "Hotbar:"), FString::Printf(TEXT("%d"), HotCell + 1), ExoUI::ColAccent });
			}
			else if (Def->Tier > 0)
			{
				Rows.Add({ EXOLOC("Уровень:", "Tier:"), FString::Printf(TEXT("%d"), Def->Tier), ExoUI::ColAccent });
			}
			const float RowH = 21.f * S;
			const float RowsTop = D.B() - 12.f * S - Rows.Num() * RowH;
			ExoUI::DrawRect(Out, Layer + 1, Geo, FVector2D(D.X + Pad, RowsTop - 6.f * S), FVector2D(InnerW, 1.f * S), WithA(ExoUI::ColBorder, Alpha));
			for (int32 i = 0; i < Rows.Num(); ++i)
			{
				const float CY = RowsTop + i * RowH + RowH * 0.5f;
				DrawMetaRow(Out, Layer + 2, Geo, D.X + Pad, D.X + D.W - Pad, CY, S, Alpha, Rows[i].Label, Rows[i].Value, Rows[i].Color);
			}
		}

		void PaintInventoryBody(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, float S, float Alpha) const
		{
			const FInvLayout& L = Layout;
			UExoInventoryComponent* Inv = GetInv();
			const TArray<FExoItemStack>& Slots = Inv ? Inv->GetSlots() : GEmptySlots;
			PaintChips(Out, Base, Geo, S, Alpha, GetActiveChipIndex());

			const FRect& GV = L.LeftView;
			const int32 HoverReal = bMouseInside ? HitSlot(LastMousePos) : INDEX_NONE;

			// Details card (not clipped by the grid viewport)
			PaintItemDetails(Out, Base + 1, Geo, S, Alpha);

			if (InvVisibleSlots.Num() == 0)
			{
				const FVector2D C(GV.X + GV.W * 0.5f, GV.Y + GV.H * 0.5f);
				ExoUI::DrawIcon(Out, Base + 2, Geo, FVector2D(C.X, C.Y - 18.f * S), 32.f * S, FName(TEXT("search")), WithA(ExoUI::ColTextFaint, Alpha), 1.6f);
				DrawTextC(Out, Base + 2, Geo, C.X, C.Y + 20.f * S, EXOLOC("Ничего не найдено", "Nothing found"), 13.f * S, WithA(ExoUI::ColTextDim, Alpha), false, 0.5f);
				return;
			}

			// Hold-to-activate hotbar lookup table (slot -> hotbar cell)
			int32 HotbarOfSlot[UExoInventoryComponent::NumSlots];
			for (int32 i = 0; i < UExoInventoryComponent::NumSlots; ++i) { HotbarOfSlot[i] = INDEX_NONE; }
			if (Inv)
			{
				for (int32 h = 0; h < UExoInventoryComponent::NumHotbar; ++h)
				{
					const int32 SlotIdx = Inv->GetHotbarSlot(h);
					if (SlotIdx >= 0 && SlotIdx < UExoInventoryComponent::NumSlots && HotbarOfSlot[SlotIdx] == INDEX_NONE)
					{
						HotbarOfSlot[SlotIdx] = h;
					}
				}
			}

			Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(GV.W + 1.f * S, GV.H + 1.f * S), FSlateLayoutTransform(FVector2D(GV.X, GV.Y)))));
			const float Stride = L.RowStride;
			const int32 NumRows = FMath::DivideAndRoundUp(InvVisibleSlots.Num(), 6);
			const int32 FirstRow = FMath::Clamp(FMath::FloorToInt(InvScrollDisp / Stride), 0, FMath::Max(0, NumRows - 1));
			const int32 LastRow = FMath::Clamp(FMath::FloorToInt((InvScrollDisp + (float)GV.H) / Stride), 0, NumRows - 1);
			for (int32 Row = FirstRow; Row <= LastRow; ++Row)
			{
				for (int32 Col = 0; Col < 6; ++Col)
				{
					const int32 DispIdx = Row * 6 + Col;
					if (DispIdx >= InvVisibleSlots.Num())
					{
						break;
					}
					const int32 SlotIdx = InvVisibleSlots[DispIdx];
					const FExoItemStack Stack = (Slots.IsValidIndex(SlotIdx)) ? Slots[SlotIdx] : FExoItemStack();
					const bool bEmpty = Stack.IsEmpty();
					const FExoItemDef* Def = bEmpty ? nullptr : ExoItems::Find(Stack.ItemId);
					const FRect Cell(GV.X + Col * Stride, GV.Y + Row * Stride - InvScrollDisp, L.RowH, L.RowH);
					if (Cell.B() < GV.Y - 1.f || Cell.Y > GV.B() + 1.f)
					{
						continue;
					}

					const bool bSel = !bEmpty && SlotIdx == SelectedSlot;
					const bool bHover = !bEmpty && SlotIdx == HoverReal && !bDragging;
					const bool bDragSrc = bDragging && SlotIdx == DragSlot;
					const bool bDropTgt = bDragging && SlotIdx == HoverReal && SlotIdx != DragSlot;

					FLinearColor Fill = bEmpty ? WithA(FLinearColor(0.070f, 0.078f, 0.092f, 0.50f), Alpha) : WithA(ExoUI::ColSlot, Alpha);
					FLinearColor Border = WithA(ExoUI::ColBorder, Alpha * (bEmpty ? 0.55f : 1.f));
					float BorderW = 1.f * S;
					if (bHover)
					{
						Fill = WithA(ExoUI::ColSlotHi, Alpha);
					}
					if (bSel)
					{
						Fill = WithA(FLinearColor(0.145f, 0.155f, 0.180f, 0.92f), Alpha);
						Border = WithA(ExoUI::ColAccent, Alpha);
						BorderW = 1.6f * S;
					}
					if (bDropTgt)
					{
						Fill = WithA(FLinearColor(0.185f, 0.170f, 0.150f, 0.92f), Alpha);
						Border = WithA(ExoUI::ColAccentHi, Alpha);
						BorderW = 1.6f * S;
					}
					ExoUI::DrawRounded(Out, Base + 2, Geo, FVector2D(Cell.X, Cell.Y), FVector2D(Cell.W, Cell.H), 10.f * S, Fill, Border, BorderW);

					if (!bEmpty && Def)
					{
						const float IconAlpha = Alpha * (bDragSrc ? 0.30f : 1.f);
						ExoUI::DrawItemIcon(Out, Base + 3, Geo, Cell.Center(), 40.f * S, Def->IconId, Def->Tint, IconAlpha);
						if (Stack.Count > 1)
						{
							ExoUI::DrawText(Out, Base + 4, Geo, FVector2D(Cell.R() - 7.f * S, Cell.B() - 20.f * S), FString::Printf(TEXT("%d"), Stack.Count), 12.f * S, WithA(ExoUI::ColText, IconAlpha), true, 1.0f, true);
						}
						const int32 HotCell = (SlotIdx >= 0 && SlotIdx < UExoInventoryComponent::NumSlots) ? HotbarOfSlot[SlotIdx] : INDEX_NONE;
						if (HotCell != INDEX_NONE)
						{
							const float BW = 16.f * S;
							const float BH = 15.f * S;
							const float BX = Cell.X + 4.f * S;
							const float BY = Cell.Y + 4.f * S;
							ExoUI::DrawRounded(Out, Base + 4, Geo, FVector2D(BX, BY), FVector2D(BW, BH), 4.5f * S,
								WithA(FLinearColor(0.03f, 0.035f, 0.045f, 0.84f), Alpha), WithA(ExoUI::ColAccentLine, Alpha), 1.f * S);
							DrawTextC(Out, Base + 5, Geo, BX + BW * 0.5f, BY + BH * 0.5f, FString::FromInt(HotCell + 1), 9.5f * S, WithA(ExoUI::ColAccentHi, Alpha), true, 0.5f);
						}
					}
				}
			}
			Out.PopClip();

			PaintScrollbar(Out, Base + 2, Geo, S, Alpha, InvScrollDisp);
		}

		// ------------------------------------------------------------------------------------------------------------
		// TAB 2 — Craft
		// ------------------------------------------------------------------------------------------------------------
		void PaintCraftBody(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, float S, float Alpha) const
		{
			const FInvLayout& L = Layout;
			UExoInventoryComponent* Inv = GetInv();
			PaintChips(Out, Base, Geo, S, Alpha, GetActiveChipIndex());

			// ---- recipe list ----
			if (CraftVisible.Num() == 0)
			{
				const FRect& V = L.LeftView;
				DrawTextC(Out, Base + 2, Geo, V.X + V.W * 0.5f, V.Y + V.H * 0.5f, EXOLOC("Нет рецептов", "No recipes"), 13.f * S, WithA(ExoUI::ColTextDim, Alpha), false, 0.5f);
			}
			Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(L.LeftView.W + 1.f * S, L.LeftView.H + 1.f * S), FSlateLayoutTransform(FVector2D(L.LeftView.X, L.LeftView.Y)))));
			const bool bListHover = bMouseInside && L.LeftView.Contains(LastMousePos);
			for (int32 i = 0; i < CraftVisible.Num(); ++i)
			{
				const FExoCraftRecipe* R = CraftVisible[i];
				const float RY = L.LeftView.Y + i * L.RowStride - CraftScrollDisp;
				if (RY + L.RowH < L.LeftView.Y - 1.f || RY > L.LeftView.B() + 1.f)
				{
					continue;
				}
				const FRect Row(L.LeftView.X, RY, L.LeftView.W, L.RowH);
				const bool bSel = (R->Id == SelectedRecipeId);
				const bool bHover = bListHover && Row.Contains(LastMousePos);

				const FLinearColor Fill = bSel
					? FLinearColor(0.135f, 0.146f, 0.170f, 0.95f)
					: (bHover ? FLinearColor(0.120f, 0.130f, 0.150f, 0.88f) : FLinearColor(0.086f, 0.093f, 0.108f, 0.74f));
				ExoUI::DrawRounded(Out, Base + 2, Geo, FVector2D(Row.X, Row.Y), FVector2D(Row.W, Row.H), 10.f * S, WithA(Fill, Alpha),
					bSel ? WithA(ExoUI::ColAccent, Alpha) : WithA(ExoUI::ColBorder, Alpha), bSel ? 1.6f * S : 1.f * S);
				if (bSel)
				{
					ExoUI::DrawRounded(Out, Base + 3, Geo, FVector2D(Row.X + 0.5f * S, Row.Y + 7.f * S), FVector2D(3.f * S, Row.H - 14.f * S), 1.5f * S, WithA(ExoUI::ColAccent, Alpha));
				}

				const FExoItemDef* Def = ExoItems::Find(R->ResultItemId);
				ExoUI::DrawItemIcon(Out, Base + 3, Geo, FVector2D(Row.X + 28.f * S, Row.Y + Row.H * 0.5f), 32.f * S,
					Def ? Def->IconId : FName(TEXT("misc")), Def ? Def->Tint : FLinearColor::White, Alpha);

				const FString Name = ExoItems::DisplayName(R->ResultItemId);
				const float NameMaxW = Row.W - 50.f * S - 36.f * S;
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(Row.X + 50.f * S, Row.Y + 4.f * S), ExoUI::Ellipsize(Name, 14.f * S, bSel, NameMaxW), 14.f * S,
					WithA(bSel ? ExoUI::ColText : FLinearColor(0.90f, 0.91f, 0.93f, 1.f), Alpha), bSel);

				const FString CountTxt = FString::Printf(TEXT("×%d"), FMath::Max(1, R->ResultCount));
				float X2 = Row.X + 50.f * S;
				X2 += DrawTextC(Out, Base + 3, Geo, X2, Row.Y + 31.f * S, CountTxt, 11.f * S, WithA(ExoUI::ColTextDim, Alpha), true);
				const FString Cat = RecipeCategoryLabelDisp(*R);
				if (!Cat.IsEmpty())
				{
					const float MaxCatW = Row.R() - X2 - 8.f * S - 34.f * S;
					if (MaxCatW > 20.f * S)
					{
						DrawTextC(Out, Base + 3, Geo, X2 + 8.f * S, Row.Y + 31.f * S, ExoUI::Ellipsize(Cat, 10.5f * S, false, MaxCatW), 10.5f * S, WithA(ExoUI::ColTextFaint, Alpha), false);
					}
				}

				const bool bCan = Inv && Inv->CanCraft(*R, 1);
				ExoUI::DrawCircle(Out, Base + 3, Geo, FVector2D(Row.R() - 15.f * S, Row.Y + Row.H * 0.5f), 3.5f * S, WithA(bCan ? ExoUI::ColGreen : ExoUI::ColTextFaint, Alpha * (bCan ? 1.f : 0.65f)));
			}
			Out.PopClip();
			PaintScrollbar(Out, Base + 2, Geo, S, Alpha, CraftScrollDisp);

			// ---- details ----
			PaintDetailsCard(Out, Base + 1, Geo, S, Alpha);
			const FRect& D = L.Details;
			const FExoCraftRecipe* R = SelectedRecipe();
			if (!R)
			{
				PaintPlaceholder(Out, Base + 2, Geo, S, Alpha, FName(TEXT("craft")), EXOLOC("Нет рецептов", "No recipes"));
				return;
			}

			const float Pad = 14.f * S;
			const float IX = D.X + Pad;
			const float IW = D.W - Pad * 2.f;
			const float CX = D.X + D.W * 0.5f;
			const FExoItemDef* Def = ExoItems::Find(R->ResultItemId);

			ExoUI::DrawCircle(Out, Base + 2, Geo, FVector2D(CX, D.Y + 52.f * S), 42.f * S, WithA(FLinearColor(1.f, 1.f, 1.f, 0.035f), Alpha));
			ExoUI::DrawItemIcon(Out, Base + 3, Geo, FVector2D(CX, D.Y + 52.f * S), 80.f * S,
				Def ? Def->IconId : FName(TEXT("misc")), Def ? Def->Tint : FLinearColor::White, Alpha);

			const FString Name = ExoItems::DisplayName(R->ResultItemId);
			ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(IX, D.Y + 98.f * S), ExoUI::Ellipsize(Name, 16.f * S, true, IW), 16.f * S, WithA(ExoUI::ColText, Alpha), true);
			const FString Cat = RecipeCategoryLabelDisp(*R);
			ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(IX, D.Y + 121.f * S), ExoUI::Ellipsize(Cat, 10.5f * S, false, IW), 10.5f * S, WithA(ExoUI::ColAccent, Alpha), false);

			FString Desc = ExoItems::RecipeDescription(*R);
			if (Desc.IsEmpty())
			{
				Desc = ExoItems::Description(R->ResultItemId);
			}
			TArray<FString> Lines;
			WrapText(Desc, 11.5f * S, false, IW, 3, Lines);
			float Y = D.Y + 139.f * S;
			for (const FString& Line : Lines)
			{
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(IX, Y), Line, 11.5f * S, WithA(ExoUI::ColTextDim, Alpha), false);
				Y += 15.f * S;
			}
			Y += 8.f * S;

			const float BtnTop = L.ActionBtn.Y;
			DrawTextC(Out, Base + 3, Geo, IX, Y, EXOLOC("Ингредиенты:", "Ingredients:"), 11.f * S, WithA(ExoUI::ColTextDim, Alpha), false);
			Y += 17.f * S;
			for (const FExoCraftIngredient& Ing : R->Ingredients)
			{
				if (Y + 22.f * S > BtnTop - 30.f * S)
				{
					break;
				}
				const FExoItemDef* IDef = ExoItems::Find(Ing.ItemId);
				ExoUI::DrawItemIcon(Out, Base + 3, Geo, FVector2D(IX + 10.f * S, Y + 10.f * S), 20.f * S,
					IDef ? IDef->IconId : FName(TEXT("misc")), IDef ? IDef->Tint : FLinearColor::White, Alpha);
				const FString IName = ExoItems::DisplayName(Ing.ItemId);
				const FString HaveNeed = FString::Printf(TEXT("%d / %d"), Inv ? Inv->CountItem(Ing.ItemId) : 0, FMath::Max(1, Ing.Count));
				const float HaveNeedW = (float)ExoUI::MeasureText(HaveNeed, 12.f * S, true).X;
				const float NameW = FMath::Max(20.f * S, IW - 27.f * S - HaveNeedW - 8.f * S);
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(IX + 25.f * S, Y + 2.f * S), ExoUI::Ellipsize(IName, 12.f * S, false, NameW), 12.f * S, WithA(ExoUI::ColText, Alpha), false);
				const bool bEnough = (Inv ? Inv->CountItem(Ing.ItemId) : 0) >= FMath::Max(1, Ing.Count);
				DrawTextC(Out, Base + 3, Geo, IX + IW, Y + 10.f * S, HaveNeed, 12.f * S, WithA(bEnough ? ExoUI::ColGreen : ExoUI::ColRed, Alpha), true, 1.0f);
				Y += 23.f * S;
			}

			// Output
			Y += 3.f * S;
			const FString OutCount = FString::Printf(TEXT("×%d"), FMath::Max(1, R->ResultCount));
			DrawTextC(Out, Base + 3, Geo, IX, Y, EXOLOC("Выход:", "Output:"), 11.5f * S, WithA(ExoUI::ColTextDim, Alpha), false);
			DrawTextC(Out, Base + 3, Geo, IX + IW, Y, OutCount, 11.5f * S, WithA(ExoUI::ColText, Alpha), true, 1.0f);

			// Craft button
			const bool bAffordable = Inv && Inv->CanCraft(*R, 1);
			PaintActionButton(Out, Base + 4, Geo, S, Alpha, EXOLOC("Создать", "Craft"), bAffordable);

			// Brief confirmation flash after a craft request
			const float FlashAge = (float)(Now - CraftFlashTime);
			if (FlashAge >= 0.f && FlashAge < 0.7f && CraftFlashRecipe == R->Id)
			{
				const float T = 1.f - FMath::Clamp(FlashAge / 0.7f, 0.f, 1.f);
				const FRect& B = L.ActionBtn;
				ExoUI::DrawRounded(Out, Base + 5, Geo, FVector2D(B.X, B.Y), FVector2D(B.W, B.H), 9.f * S, WithA(ExoUI::ColGreen, 0.30f * T), WithA(ExoUI::ColGreen, T), 1.6f * S);
				ExoUI::DrawIcon(Out, Base + 6, Geo, FVector2D(B.X + 16.f * S, B.Y + B.H * 0.5f), 14.f * S, FName(TEXT("check")), WithA(ExoUI::ColText, T), 2.0f);
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// TAB 3 — Build (+ software 3D cube preview texture)
		// ------------------------------------------------------------------------------------------------------------
		void RasterizePreview(const FLinearColor& InTint, float YawDeg, float PitchDeg) const
		{
			const int32 N = PreviewTexSize;
			PreviewPixels.SetNumUninitialized(N * N);
			PreviewZ.SetNumUninitialized(N * N);
			for (int32 i = 0; i < N * N; ++i)
			{
				PreviewZ[i] = 1e9f;
			}

			const float Yaw = FMath::DegreesToRadians(YawDeg);
			const float Pitch = FMath::DegreesToRadians(PitchDeg);
			const float Cy = FMath::Cos(Yaw), Sy = FMath::Sin(Yaw);
			const float Cp = FMath::Cos(Pitch), Sp = FMath::Sin(Pitch);
			auto Rot = [Cy, Sy, Cp, Sp](float X, float Y, float Z) -> FVector3f
			{
				const float X1 = X * Cy + Z * Sy;
				const float Z1 = -X * Sy + Z * Cy;
				const float Y2 = Y * Cp - Z1 * Sp;
				const float Z2 = Y * Sp + Z1 * Cp;
				return FVector3f(X1, Y2, Z2);
			};

			const float CamDist = 3.5f;
			const float Focal = (float)N * 1.86f;
			const float Half = (float)N * 0.5f;
			const FVector3f Cam(0.f, 0.f, CamDist);
			const FVector3f LightDir = FVector3f(-0.42f, 0.72f, 0.55f).GetSafeNormal();
			const FLinearColor Tint(FMath::Max(InTint.R, 0.10f), FMath::Max(InTint.G, 0.10f), FMath::Max(InTint.B, 0.10f), 1.f);

			struct FFace { float Nrm[3]; float V[4][3]; };
			static const FFace Faces[6] = {
				// +Z front
				{ { 0.f, 0.f, 1.f }, { { -0.5f, -0.5f, 0.5f }, { 0.5f, -0.5f, 0.5f }, { 0.5f, 0.5f, 0.5f }, { -0.5f, 0.5f, 0.5f } } },
				// -Z back
				{ { 0.f, 0.f, -1.f }, { { 0.5f, -0.5f, -0.5f }, { -0.5f, -0.5f, -0.5f }, { -0.5f, 0.5f, -0.5f }, { 0.5f, 0.5f, -0.5f } } },
				// +X right
				{ { 1.f, 0.f, 0.f }, { { 0.5f, -0.5f, 0.5f }, { 0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } } },
				// -X left
				{ { -1.f, 0.f, 0.f }, { { -0.5f, -0.5f, -0.5f }, { -0.5f, -0.5f, 0.5f }, { -0.5f, 0.5f, 0.5f }, { -0.5f, 0.5f, -0.5f } } },
				// +Y top
				{ { 0.f, 1.f, 0.f }, { { -0.5f, 0.5f, 0.5f }, { 0.5f, 0.5f, 0.5f }, { 0.5f, 0.5f, -0.5f }, { -0.5f, 0.5f, -0.5f } } },
				// -Y bottom
				{ { 0.f, -1.f, 0.f }, { { -0.5f, -0.5f, -0.5f }, { 0.5f, -0.5f, -0.5f }, { 0.5f, -0.5f, 0.5f }, { -0.5f, -0.5f, 0.5f } } },
			};

			static const float UvU[4] = { 0.f, 1.f, 1.f, 0.f };
			static const float UvV[4] = { 0.f, 0.f, 1.f, 1.f };
			static const int32 Tris[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };

			for (int32 Fi = 0; Fi < 6; ++Fi)
			{
				const FFace& F = Faces[Fi];
				const FVector3f Nrm = Rot(F.Nrm[0], F.Nrm[1], F.Nrm[2]);
				FVector3f Ctr(0.f, 0.f, 0.f);
				for (int32 k = 0; k < 4; ++k)
				{
					Ctr += Rot(F.V[k][0], F.V[k][1], F.V[k][2]);
				}
				Ctr *= 0.25f;
				if (FVector3f::DotProduct(Nrm, Ctr - Cam) >= -0.0001f)
				{
					continue; // back-facing
				}

				const float NdL = FMath::Max(0.f, FVector3f::DotProduct(Nrm, LightDir));
				const float Light = 0.42f + 0.70f * NdL;
				const FColor FaceCol = FLinearColor(Tint.R * Light, Tint.G * Light, Tint.B * Light, 1.f).ToFColor(true);

				float SX[4], SY[4], InvZ[4];
				for (int32 k = 0; k < 4; ++k)
				{
					const FVector3f R = Rot(F.V[k][0], F.V[k][1], F.V[k][2]);
					const float ViewZ = FMath::Max(CamDist - R.Z, 0.05f);
					const float IZ = 1.f / ViewZ;
					InvZ[k] = IZ;
					SX[k] = Half + R.X * Focal * IZ;
					SY[k] = Half - R.Y * Focal * IZ;
				}

				for (int32 Ti = 0; Ti < 2; ++Ti)
				{
					const int32 I0 = Tris[Ti][0], I1 = Tris[Ti][1], I2 = Tris[Ti][2];
					const float X0 = SX[I0], Y0 = SY[I0], X1 = SX[I1], Y1 = SY[I1], X2 = SX[I2], Y2 = SY[I2];
					const float Area = (X1 - X0) * (Y2 - Y0) - (X2 - X0) * (Y1 - Y0);
					if (FMath::Abs(Area) < 1e-5f)
					{
						continue;
					}
					const float InvArea = 1.f / Area;
					const int32 MinX = FMath::Clamp(FMath::FloorToInt(FMath::Min3(X0, X1, X2)), 0, N - 1);
					const int32 MaxX = FMath::Clamp(FMath::CeilToInt(FMath::Max3(X0, X1, X2)), 0, N - 1);
					const int32 MinY = FMath::Clamp(FMath::FloorToInt(FMath::Min3(Y0, Y1, Y2)), 0, N - 1);
					const int32 MaxY = FMath::Clamp(FMath::CeilToInt(FMath::Max3(Y0, Y1, Y2)), 0, N - 1);
					for (int32 PY = MinY; PY <= MaxY; ++PY)
					{
						const float Py = (float)PY + 0.5f;
						for (int32 PX = MinX; PX <= MaxX; ++PX)
						{
							const float Px = (float)PX + 0.5f;
							const float W0 = ((X1 - Px) * (Y2 - Py) - (X2 - Px) * (Y1 - Py)) * InvArea;
							const float W1 = ((X2 - Px) * (Y0 - Py) - (X0 - Px) * (Y2 - Py)) * InvArea;
							const float W2 = 1.f - W0 - W1;
							if (W0 < -0.0005f || W1 < -0.0005f || W2 < -0.0005f)
							{
								continue;
							}
							const float IZ = W0 * InvZ[I0] + W1 * InvZ[I1] + W2 * InvZ[I2];
							if (IZ <= 1e-6f)
							{
								continue;
							}
							const float Z = 1.f / IZ;
							const int32 Idx = PY * N + PX;
							if (Z >= PreviewZ[Idx])
							{
								continue;
							}
							PreviewZ[Idx] = Z;

							const float UU = (W0 * UvU[I0] * InvZ[I0] + W1 * UvU[I1] * InvZ[I1] + W2 * UvU[I2] * InvZ[I2]) * Z;
							const float VV = (W0 * UvV[I0] * InvZ[I0] + W1 * UvV[I1] * InvZ[I1] + W2 * UvV[I2] * InvZ[I2]) * Z;

							// Soft bevel highlight near the face edges + subtle deterministic grain
							const float Edge = FMath::Min(FMath::Min(UU, 1.f - UU), FMath::Min(VV, 1.f - VV));
							float Shade = 1.f;
							if (Edge < 0.07f)
							{
								const float T = (0.07f - FMath::Max(Edge, 0.f)) / 0.07f;
								Shade += 0.17f * T * T;
							}
							const uint32 H = ((uint32)PX * 73856093u) ^ ((uint32)PY * 19349663u) ^ ((uint32)Fi * 83492791u);
							Shade *= 0.955f + 0.09f * (float)((H >> 8) & 255u) / 255.f;

							int32 Rr = (int32)(FaceCol.R * Shade + 0.5f);
							int32 Gg = (int32)(FaceCol.G * Shade + 0.5f);
							int32 Bb = (int32)(FaceCol.B * Shade + 0.5f);
							if (Edge < 0.022f)
							{
								Rr += 16;
								Gg += 16;
								Bb += 16;
							}
							FColor OutCol;
							OutCol.R = (uint8)FMath::Clamp(Rr, 0, 255);
							OutCol.G = (uint8)FMath::Clamp(Gg, 0, 255);
							OutCol.B = (uint8)FMath::Clamp(Bb, 0, 255);
							OutCol.A = 255;
							PreviewPixels[Idx] = OutCol;
						}
					}
				}
			}

			// Background, studio glow, ground shadow and rounded-corner alpha mask
			for (int32 PY = 0; PY < N; ++PY)
			{
				for (int32 PX = 0; PX < N; ++PX)
				{
					const int32 Idx = PY * N + PX;
					const float Fx = (float)PX + 0.5f;
					const float Fy = (float)PY + 0.5f;
					const float Rr0 = 26.f;
					const float Qx = FMath::Abs(Fx - Half) - (Half - Rr0);
					const float Qy = FMath::Abs(Fy - Half) - (Half - Rr0);
					const float Ox = FMath::Max(Qx, 0.f);
					const float Oy = FMath::Max(Qy, 0.f);
					const float Sdf = FMath::Min(FMath::Max(Qx, Qy), 0.f) + FMath::Sqrt(Ox * Ox + Oy * Oy) - Rr0;
					const uint8 CornerA = (uint8)FMath::RoundToInt(FMath::Clamp(0.5f - Sdf, 0.f, 1.f) * 255.f);

					if (PreviewZ[Idx] > 5e8f)
					{
						const float Tx = (float)PX / (float)(N - 1);
						const float Ty = (float)PY / (float)(N - 1);
						float Rr = FMath::Lerp(36.f, 18.f, Ty);
						float Gg = FMath::Lerp(40.f, 20.f, Ty);
						float Bb = FMath::Lerp(48.f, 24.f, Ty);
						const float Gx = (Fx - (float)N * 0.48f) / ((float)N * 0.56f);
						const float Gy = (Fy - (float)N * 0.42f) / ((float)N * 0.56f);
						const float Glow = FMath::Clamp(1.f - FMath::Sqrt(Gx * Gx + Gy * Gy), 0.f, 1.f);
						Rr += Glow * Glow * 16.f * (0.6f + 0.4f * Tx);
						Gg += Glow * Glow * 17.f * (0.6f + 0.4f * Tx);
						Bb += Glow * Glow * 21.f * (0.6f + 0.4f * Tx);
						// Soft ground shadow ellipse under the cube
						const float ShX = (Fx - Half) / ((float)N * 0.33f);
						const float ShY = (Fy - (float)N * 0.80f) / ((float)N * 0.075f);
						const float Sd = ShX * ShX + ShY * ShY;
						if (Sd < 1.f)
						{
							const float K = 1.f - 0.55f * (1.f - Sd);
							Rr *= K;
							Gg *= K;
							Bb *= K;
						}
						FColor OutCol;
						OutCol.R = (uint8)FMath::Clamp((int32)Rr, 0, 255);
						OutCol.G = (uint8)FMath::Clamp((int32)Gg, 0, 255);
						OutCol.B = (uint8)FMath::Clamp((int32)Bb, 0, 255);
						OutCol.A = CornerA;
						PreviewPixels[Idx] = OutCol;
					}
					else
					{
						PreviewPixels[Idx].A = CornerA;
					}
				}
			}
		}

		void CreatePreviewTexture() const
		{
			const int32 N = PreviewTexSize;
			UTexture2D* Tex = UTexture2D::CreateTransient(N, N, PF_B8G8R8A8, NAME_None,
				TConstArrayView64<uint8>((const uint8*)PreviewPixels.GetData(), (int64)PreviewPixels.Num() * (int64)sizeof(FColor)));
			if (!Tex)
			{
				return;
			}
			Tex->SRGB = true;
			Tex->Filter = TF_Bilinear;
			Tex->AddressX = TA_Clamp;
			Tex->AddressY = TA_Clamp;
			Tex->NeverStream = true;
			Tex->UpdateResource();
			PreviewTexture.Reset(Tex);
			PreviewBrush.SetResourceObject(Tex);
			PreviewBrush.ImageSize = FVector2D((float)N, (float)N);
			PreviewBrush.DrawAs = ESlateBrushDrawType::Image;
			PreviewBrush.Tiling = ESlateBrushTileType::NoTile;
			PreviewBrush.ImageType = ESlateBrushImageType::FullColor;
			PreviewBrush.TintColor = FLinearColor::White;
			PreviewLastRasterTime = Now;
			bPreviewDirty = false;
		}

		void UploadPreviewTexture() const
		{
			UTexture2D* Tex = PreviewTexture.Get();
			if (!Tex || !Tex->GetPlatformData() || Tex->GetPlatformData()->Mips.Num() == 0)
			{
				return;
			}
			FTexture2DMipMap& Mip = Tex->GetPlatformData()->Mips[0];
			void* Data = Mip.BulkData.Lock(LOCK_READ_WRITE);
			FMemory::Memcpy(Data, PreviewPixels.GetData(), (SIZE_T)PreviewPixels.Num() * sizeof(FColor));
			Mip.BulkData.Unlock();
			Tex->UpdateResource();
			PreviewLastRasterTime = Now;
			bPreviewDirty = false;
		}

		/** Stage 5.2: Slate brush pointing at a 3D preview render target (owned by UExoBlockPreviewSubsystem). */
		void SetupRTBrush(FSlateBrush& Brush, UTexture* Tex, int32 Size) const
		{
			Brush = FSlateBrush();
			Brush.DrawAs = ESlateBrushDrawType::Image;
			Brush.Tiling = ESlateBrushTileType::NoTile;
			Brush.ImageType = ESlateBrushImageType::FullColor;
			Brush.ImageSize = FVector2D((float)FMath::Max(1, Size), (float)FMath::Max(1, Size));
			Brush.TintColor = FLinearColor::White;
			Brush.SetResourceObject(Tex);
		}

		UExoBlockPreviewSubsystem* GetPreviewSub() const
		{
			if (UExoBlockPreviewSubsystem* Prev = PreviewSub.Get())
			{
				return Prev;
			}
			if (UExoUISubsystem* U = UI.Get())
			{
				if (UWorld* W = U->GetWorld())
				{
					PreviewSub = W->GetSubsystem<UExoBlockPreviewSubsystem>();
					return PreviewSub.Get();
				}
			}
			return nullptr;
		}

		/**
		 * Keeps the preview in sync with the selected block / rotation (~30 Hz while on the Build tab).
		 * Stage 5.2: drives the real 3D preview (UExoBlockPreviewSubsystem → render target with the block's actual mesh and
		 * PBR materials, orbited by PreviewYawDeg / PreviewPitchDeg). The legacy software-rasterised cube below only runs
		 * when the 3D stage is unavailable (headless / mesh load failure).
		 */
		void UpdatePreview(const FExoBlockDef* Block) const
		{
			const FLinearColor Tint = Block ? Block->Tint : FLinearColor(0.55f, 0.38f, 0.22f);
			const FName BlockId = Block ? Block->Id : NAME_None;
			if (PreviewLastAutoTime <= 0.0)
			{
				PreviewLastAutoTime = Now;
			}
			const float AutoDt = FMath::Clamp((float)(Now - PreviewLastAutoTime), 0.f, 0.1f);
			PreviewLastAutoTime = Now;
			if (!bPreviewDrag && Now >= PreviewAutoResumeTime && AutoDt > 0.f)
			{
				PreviewYawDeg = FMath::Fmod(PreviewYawDeg + AutoDt * 24.f + 360.f, 360.f);
				if (Now - PreviewLastRasterTime >= (1.0 / 30.0))
				{
					bPreviewDirty = true; // auto-rotation frame due
				}
			}

			// ---- Stage 5.2: real 3D mesh preview. SetMainBlock/SetMainSpin only record state; the subsystem's Tick
			// swaps the mesh, captures at ~30 Hz and fills the render target that PaintBuildBody draws below.
			if (UExoBlockPreviewSubsystem* Prev = GetPreviewSub())
			{
				if (Prev->SetMainBlock(BlockId))
				{
					Prev->SetMainSpin(PreviewYawDeg, PreviewPitchDeg);
					if (Prev->IsMainPreviewReady())
					{
						return; // real 3D preview active — no software rasterisation needed
					}
				}
			}

			// ---- Legacy fallback: software-rasterised tinted cube.
			if (PreviewRasterBlockId != BlockId || !PreviewRasterTint.Equals(Tint, 0.002f))
			{
				PreviewRasterBlockId = BlockId;
				PreviewRasterTint = Tint;
				bPreviewDirty = true;
			}
			const bool bDue = (Now - PreviewLastRasterTime) >= (1.0 / 30.0);
			const bool bNeedNewTexture = !PreviewTexture.IsValid();
			if (bNeedNewTexture || bPreviewDirty || (bDue && !bPreviewDrag && Now >= PreviewAutoResumeTime))
			{
				RasterizePreview(Tint, PreviewYawDeg, PreviewPitchDeg);
				if (!PreviewTexture.IsValid())
				{
					CreatePreviewTexture();
				}
				else
				{
					UploadPreviewTexture();
				}
				PreviewLastRasterTime = Now;
				bPreviewDirty = false;
			}
		}

		void PaintBuildBody(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, float S, float Alpha) const
		{
			const FInvLayout& L = Layout;
			UExoInventoryComponent* Inv = GetInv();
			UExoBlockPreviewSubsystem* PrevSub = GetPreviewSub();
			PaintChips(Out, Base, Geo, S, Alpha, GetActiveChipIndex());

			// ---- block list (Stage 5: unified ExoBlocks registry: wood / stone / functional / metal) ----
			if (BuildVisible.Num() == 0)
			{
				const FRect& V = L.LeftView;
				DrawTextC(Out, Base + 2, Geo, V.X + V.W * 0.5f, V.Y + V.H * 0.5f, EXOLOC("Нет блоков", "No blocks"), 13.f * S, WithA(ExoUI::ColTextDim, Alpha), false, 0.5f);
			}
			Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(L.LeftView.W + 1.f * S, L.LeftView.H + 1.f * S), FSlateLayoutTransform(FVector2D(L.LeftView.X, L.LeftView.Y)))));
			const bool bListHover = bMouseInside && L.LeftView.Contains(LastMousePos);
			for (int32 i = 0; i < BuildVisible.Num(); ++i)
			{
				const FExoBlockDef* B = BuildVisible[i];
				const float RY = L.LeftView.Y + i * L.RowStride - BuildScrollDisp;
				if (RY + L.RowH < L.LeftView.Y - 1.f || RY > L.LeftView.B() + 1.f)
				{
					continue;
				}
				const FRect Row(L.LeftView.X, RY, L.LeftView.W, L.RowH);
				const bool bSel = (B->Id == SelectedBlockId);
				const bool bHover = bListHover && Row.Contains(LastMousePos);
				const TArray<FExoCraftIngredient>& CostBig = ExoBlocks::CostFor(*B, 0);

				const FLinearColor Fill = bSel
					? FLinearColor(0.135f, 0.146f, 0.170f, 0.95f)
					: (bHover ? FLinearColor(0.120f, 0.130f, 0.150f, 0.88f) : FLinearColor(0.086f, 0.093f, 0.108f, 0.74f));
				ExoUI::DrawRounded(Out, Base + 2, Geo, FVector2D(Row.X, Row.Y), FVector2D(Row.W, Row.H), 10.f * S, WithA(Fill, Alpha),
					bSel ? WithA(ExoUI::ColAccent, Alpha) : WithA(ExoUI::ColBorder, Alpha), bSel ? 1.6f * S : 1.f * S);
				if (bSel)
				{
					ExoUI::DrawRounded(Out, Base + 3, Geo, FVector2D(Row.X + 0.5f * S, Row.Y + 8.f * S), FVector2D(3.f * S, Row.H - 16.f * S), 1.5f * S, WithA(ExoUI::ColAccent, Alpha));
				}

				const float CY = Row.Y + Row.H * 0.5f;
				// Stage 5.2: real 3D thumbnail tile (cached render target of the block's actual mesh with its PBR materials).
				// Until the thumbnail capture is ready (or when the 3D preview stage is unavailable) the 2D atlas icon is drawn.
				{
					const float TileSize = 40.f * S;
					const FVector2D TilePos(Row.X + 6.f * S, CY - TileSize * 0.5f);
					ExoUI::DrawRounded(Out, Base + 3, Geo, TilePos, FVector2D(TileSize, TileSize), 8.f * S,
						WithA(FLinearColor(0.030f, 0.033f, 0.042f, 0.94f), Alpha),
						WithA(bSel ? ExoUI::ColAccentLine : ExoUI::ColBorder, Alpha), 1.f * S);
					UTexture* ThumbTex = PrevSub ? PrevSub->FindBlockThumbnail(B->Id) : nullptr;
					if (!ThumbTex && PrevSub)
					{
						ThumbTex = PrevSub->GetBlockThumbnail(B->Id); // queues the capture; returns nullptr until ready
					}
					if (ThumbTex && PrevSub)
					{
						FSlateBrush& ThumbBrush = BlockThumbBrushes.FindOrAdd(B->Id);
						if (ThumbBrush.GetResourceObject() != ThumbTex)
						{
							SetupRTBrush(ThumbBrush, ThumbTex, PrevSub->GetThumbnailSize());
						}
						const float Inset = 2.f * S;
						FSlateDrawElement::MakeBox(Out, Base + 4,
							Geo.ToPaintGeometry(FVector2D(TileSize - Inset * 2.f, TileSize - Inset * 2.f), FSlateLayoutTransform(TilePos + FVector2D(Inset, Inset))),
							&ThumbBrush, ESlateDrawEffect::None, FLinearColor(1.f, 1.f, 1.f, Alpha));
					}
					else
					{
						ExoUI::DrawItemIcon(Out, Base + 4, Geo, FVector2D(Row.X + 27.f * S, CY), 30.f * S, B->IconId, B->Tint, Alpha);
					}
				}

				const FString Name = ExoBlocks::DisplayName(B->Id);
				const float NameMaxW = Row.W - 50.f * S - 146.f * S;
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(Row.X + 50.f * S, Row.Y + 6.f * S), ExoUI::Ellipsize(Name, 14.f * S, bSel, NameMaxW), 14.f * S,
					WithA(bSel ? ExoUI::ColText : FLinearColor(0.90f, 0.91f, 0.93f, 1.f), Alpha), bSel);
				// footprint on the 1 m grid / on the 0.25 m grid (e.g. "1×1×1 м / 0.25×0.25×0.25 м")
				const FString SizeTxt = FString::Printf(TEXT("%s / %s"), *FormatBlockDims(ExoBlocks::SizeCellsFor(*B, 0), 0), *FormatBlockDims(ExoBlocks::SizeCellsFor(*B, 1), 1));
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(Row.X + 50.f * S, Row.Y + 25.f * S), ExoUI::Ellipsize(SizeTxt, 11.f * S, false, NameMaxW), 11.f * S, WithA(ExoUI::ColTextDim, Alpha), false);

				const bool bAfford = Inv && CanPlaceFrame(Inv, *B);
				const float DotX = Row.R() - 15.f * S;
				ExoUI::DrawCircle(Out, Base + 3, Geo, FVector2D(DotX, CY), 8.f * S, WithA(bAfford ? ExoUI::ColGreen : ExoUI::ColRed, Alpha * 0.18f));
				ExoUI::DrawCircle(Out, Base + 3, Geo, FVector2D(DotX, CY), 4.f * S, WithA(bAfford ? ExoUI::ColGreen : ExoUI::ColRed, Alpha));

				// big-grid cost summary (icons + counts); small-grid costs live in the details pane
				float RightEdge = DotX - 14.f * S;
				for (int32 c = CostBig.Num() - 1; c >= 0; --c)
				{
					const FExoCraftIngredient& Ing = CostBig[c];
					const FString Cnt = FString::Printf(TEXT("×%d"), FMath::Max(1, Ing.Count));
					const float CntW = (float)ExoUI::MeasureText(Cnt, 11.5f * S, true).X;
					const float ItemW = 18.f * S + 3.f * S + CntW;
					const float SX = RightEdge - ItemW;
					if (SX < Row.X + 50.f * S + 126.f * S)
					{
						break;
					}
					const FExoItemDef* CDef = ExoItems::Find(Ing.ItemId);
					ExoUI::DrawItemIcon(Out, Base + 3, Geo, FVector2D(SX + 9.f * S, CY), 18.f * S,
						CDef ? CDef->IconId : FName(TEXT("misc")), CDef ? CDef->Tint : FLinearColor::White, Alpha);
					DrawTextC(Out, Base + 3, Geo, SX + 21.f * S, CY, Cnt, 11.5f * S, WithA(ExoUI::ColTextDim, Alpha), true);
					RightEdge = SX - 8.f * S;
				}
			}
			Out.PopClip();
			PaintScrollbar(Out, Base + 2, Geo, S, Alpha, BuildScrollDisp);

			// ---- details card + live 3D preview ----
			PaintDetailsCard(Out, Base + 1, Geo, S, Alpha);
			const FRect& D = L.Details;
			const FExoBlockDef* B = SelectedBlock();
			if (!B)
			{
				PaintPlaceholder(Out, Base + 2, Geo, S, Alpha, FName(TEXT("build")), EXOLOC("Нет блоков", "No blocks"));
				return;
			}

			UpdatePreview(B);

			const FRect& PV = L.PreviewCard;
			const float Radius = PV.W * (26.f / (float)PreviewTexSize);
			UTexture* PreviewRT = (PrevSub && PrevSub->IsMainPreviewReady()) ? PrevSub->GetMainPreviewTexture() : nullptr;
			if (PreviewRT)
			{
				// Stage 5.2: real 3D preview render target (the selected block's actual mesh, orbiting). Near-black card so
				// the capture's black background blends into the frame; the outline turns orange while dragging to rotate.
				const FLinearColor CardFill(0.020f, 0.022f, 0.028f, 0.96f);
				const FLinearColor CardBorder = bPreviewDrag ? ExoUI::ColAccent : ExoUI::ColBorder;
				ExoUI::DrawShadow(Out, Base + 1, Geo, FVector2D(PV.X, PV.Y), FVector2D(PV.W, PV.H), Radius, 5.f * S, 0.30f * Alpha);
				ExoUI::DrawRounded(Out, Base + 2, Geo, FVector2D(PV.X, PV.Y), FVector2D(PV.W, PV.H), Radius, WithA(CardFill, Alpha), WithA(CardBorder, Alpha), bPreviewDrag ? 1.6f * S : 1.f * S);
				if (PreviewRTBrushTex.Get() != PreviewRT)
				{
					PreviewRTBrushTex = PreviewRT;
					SetupRTBrush(PreviewRTBrush, PreviewRT, PrevSub->GetMainPreviewSize());
				}
				const float Inset = 2.f * S;
				FSlateDrawElement::MakeBox(Out, Base + 3,
					Geo.ToPaintGeometry(FVector2D(PV.W - Inset * 2.f, PV.H - Inset * 2.f), FSlateLayoutTransform(FVector2D(PV.X + Inset, PV.Y + Inset))),
					&PreviewRTBrush, ESlateDrawEffect::None, FLinearColor(1.f, 1.f, 1.f, Alpha));
				// Small "drag to rotate" affordance in the top-right corner of the card.
				ExoUI::DrawIcon(Out, Base + 4, Geo, FVector2D(PV.R() - 11.f * S, PV.Y + 11.f * S), 11.f * S, FName(TEXT("rotate")),
					WithA(bPreviewDrag ? ExoUI::ColAccentHi : FLinearColor(1.f, 1.f, 1.f, 0.55f), Alpha), 1.6f * S);
			}
			else
			{
				// Legacy software cube fallback (headless / 3D preview stage unavailable).
				ExoUI::DrawRounded(Out, Base + 2, Geo, FVector2D(PV.X, PV.Y), FVector2D(PV.W, PV.H), Radius, WithA(FLinearColor(0.06f, 0.066f, 0.08f, 0.92f), Alpha), WithA(ExoUI::ColBorder, Alpha), 1.f * S);
				if (PreviewTexture.IsValid())
				{
					FSlateDrawElement::MakeBox(Out, Base + 3, Geo.ToPaintGeometry(FVector2D(PV.W, PV.H), FSlateLayoutTransform(FVector2D(PV.X, PV.Y))), &PreviewBrush, ESlateDrawEffect::None, FLinearColor(1.f, 1.f, 1.f, Alpha));
				}
			}

			const float Pad = 12.f * S;
			const float IX = D.X + Pad;
			const float IW = D.W - Pad * 2.f;

			// header: preview thumbnail on the left, name + both footprint lines on the right
			const float TX = PV.R() + 10.f * S;
			const float TW = FMath::Max(40.f * S, IX + IW - TX);
			{
				TArray<FString> NameLines;
				WrapText(ExoBlocks::DisplayName(B->Id), 13.f * S, true, TW, 2, NameLines);
				float NY = PV.Y + 1.f * S;
				for (const FString& NL : NameLines)
				{
					ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(TX, NY), NL, 13.f * S, WithA(ExoUI::ColText, Alpha), true);
					NY += 16.f * S;
				}
				const FString Size1 = FString::Printf(TEXT("%s: %s"), *EXOLOC("Сетка 1 м", "1 m grid"), *FormatBlockDims(ExoBlocks::SizeCellsFor(*B, 0), 0));
				const FString Size2 = FString::Printf(TEXT("%s: %s"), *EXOLOC("Сетка 0.25 м", "0.25 m grid"), *FormatBlockDims(ExoBlocks::SizeCellsFor(*B, 1), 1));
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(TX, NY), ExoUI::Ellipsize(Size1, 10.f * S, false, TW), 10.f * S, WithA(ExoUI::ColTextDim, Alpha), false);
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(TX, NY + 13.f * S), ExoUI::Ellipsize(Size2, 10.f * S, false, TW), 10.f * S, WithA(ExoUI::ColTextFaint, Alpha), false);
			}

			float Y = PV.B() + 8.f * S;
			FString Desc = ExoBlocks::Description(B->Id);
			if (Desc.IsEmpty())
			{
				Desc = B->DescRu;
			}
			{
				TArray<FString> Lines;
				WrapText(Desc, 11.f * S, false, IW, 2, Lines);
				for (const FString& Line : Lines)
				{
					ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(IX, Y), Line, 11.f * S, WithA(ExoUI::ColTextDim, Alpha), false);
					Y += 13.5f * S;
				}
			}
			Y += 5.f * S;

			const TArray<FExoCraftIngredient>& CostBig = ExoBlocks::CostFor(*B, 0);
			const TArray<FExoCraftIngredient>& CostSmall = ExoBlocks::CostFor(*B, 1);
			const bool bAfford = Inv && CanPlaceFrame(Inv, *B);
			const float StatusCY = L.ActionBtn.Y - 15.f * S;

			// primary cost: 1 m grid (complete block cost with have / need)
			DrawTextC(Out, Base + 3, Geo, IX, Y + 5.f * S, FString::Printf(TEXT("%s (%s):"), *EXOLOC("Стоимость", "Cost"), *EXOLOC("сетка 1 м", "1 m grid")), 10.5f * S, WithA(ExoUI::ColTextDim, Alpha), false);
			Y += 15.f * S;

			// secondary hint: small-grid cost (compact, wrapped to two lines)
			TArray<FString> SmallLines;
			{
				const FString SmallTxt = FString::Printf(TEXT("%s: %s"), *EXOLOC("Малая сетка", "Small grid"), *CompactCostText(CostSmall));
				WrapText(SmallTxt, 9.5f * S, false, IW, 2, SmallLines);
			}
			const float SmallH = SmallLines.Num() > 0 ? (float)SmallLines.Num() * 11.5f * S : 0.f;
			const float CostBottomLimit = StatusCY - 10.f * S - SmallH;

			for (const FExoCraftIngredient& Ing : CostBig)
			{
				if (Y + 19.f * S > CostBottomLimit)
				{
					break;
				}
				const FExoItemDef* IDef = ExoItems::Find(Ing.ItemId);
				const int32 Have = Inv ? Inv->CountItem(Ing.ItemId) : 0;
				const int32 Need = FMath::Max(1, Ing.Count);
				ExoUI::DrawItemIcon(Out, Base + 3, Geo, FVector2D(IX + 8.f * S, Y + 9.f * S), 17.f * S,
					IDef ? IDef->IconId : FName(TEXT("misc")), IDef ? IDef->Tint : FLinearColor::White, Alpha);
				const FString IName = ExoItems::DisplayName(Ing.ItemId);
				const FString HaveNeed = FString::Printf(TEXT("%d / %d"), Have, Need);
				const float HaveNeedW = (float)ExoUI::MeasureText(HaveNeed, 11.5f * S, true).X;
				const float NameW = FMath::Max(20.f * S, IW - 22.f * S - HaveNeedW - 8.f * S);
				ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(IX + 21.f * S, Y + 2.f * S), ExoUI::Ellipsize(IName, 11.5f * S, false, NameW), 11.5f * S, WithA(ExoUI::ColText, Alpha), false);
				DrawTextC(Out, Base + 3, Geo, IX + IW, Y + 9.f * S, HaveNeed, 11.5f * S, WithA(Have >= Need ? ExoUI::ColGreen : ExoUI::ColRed, Alpha), true, 1.0f);
				Y += 19.f * S;
			}

			// small-grid cost hint (dim, under the big-grid rows)
			{
				float SY = CostBottomLimit + 2.f * S;
				for (const FString& Line : SmallLines)
				{
					ExoUI::DrawText(Out, Base + 3, Geo, FVector2D(IX, SY), Line, 9.5f * S, WithA(ExoUI::ColTextFaint, Alpha), false);
					SY += 11.5f * S;
				}
			}

			// Status line anchored above the action button (frame rule: >= 1 unit of any ingredient of either grid cost)
			ExoUI::DrawCircle(Out, Base + 3, Geo, FVector2D(IX + 4.f * S, StatusCY), 3.5f * S, WithA(bAfford ? ExoUI::ColGreen : ExoUI::ColRed, Alpha));
			DrawTextC(Out, Base + 3, Geo, IX + 13.f * S, StatusCY, bAfford ? EXOLOC("Можно построить", "Available to build") : EXOLOC("Недостаточно ресурсов", "Not enough resources"), 11.5f * S, WithA(bAfford ? ExoUI::ColGreen : ExoUI::ColRed, Alpha), true);

			PaintActionButton(Out, Base + 4, Geo, S, Alpha, EXOLOC("Выбрать", "Select"), bAfford);
		}

		// ------------------------------------------------------------------------------------------------------------
		// Footer hints + context menu
		// ------------------------------------------------------------------------------------------------------------
		float DrawKeyHint(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, float S, const FString& Key, const FString& Desc) const
		{
			const float KeyFont = 10.5f * S;
			const float DescFont = 11.5f * S;
			const float KW = FMath::Max(20.f * S, (float)ExoUI::MeasureText(Key, KeyFont, true).X + 11.f * S);
			const float KH = 19.f * S;
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(X, CenterY - KH * 0.5f), FVector2D(KW, KH), 4.5f * S, ExoUI::ColSlotHi, ExoUI::ColBorderHi, 1.f * S);
			DrawTextC(Out, Layer + 1, Geo, X + KW * 0.5f, CenterY, Key, KeyFont, ExoUI::ColText, true, 0.5f);
			const float DX = X + KW + 5.f * S;
			const float DW = DrawTextC(Out, Layer + 1, Geo, DX, CenterY, Desc, DescFont, ExoUI::ColTextDim, false, 0.0f);
			return DX + DW;
		}

		void PaintFooter(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, EExoInventoryTab Tab) const
		{
			const FInvLayout& L = Layout;
			struct FHint { FString Key; FString Desc; };
			TArray<FHint, TInlineAllocator<6>> Hints;
			if (Tab == EExoInventoryTab::Inventory)
			{
				Hints.Add({ EXOLOC("ЛКМ", "LMB"), EXOLOC("Выбрать", "Select") });
				Hints.Add({ EXOLOC("Ctrl+ЛКМ", "Ctrl+LMB"), EXOLOC("Разделить", "Split") });
				Hints.Add({ EXOLOC("Shift+ЛКМ", "Shift+LMB"), EXOLOC("В ячейку", "To hotbar") });
				Hints.Add({ EXOLOC("Del", "Del"), EXOLOC("Выбросить", "Drop") });
				Hints.Add({ EXOLOC("ПКМ", "RMB"), EXOLOC("Меню", "Menu") });
			}
			else if (Tab == EExoInventoryTab::Craft)
			{
				Hints.Add({ EXOLOC("ЛКМ", "LMB"), EXOLOC("Выбрать рецепт", "Select recipe") });
				Hints.Add({ EXOLOC("Колесо", "Wheel"), EXOLOC("Прокрутка", "Scroll") });
				Hints.Add({ EXOLOC("Esc", "Esc"), EXOLOC("Закрыть", "Close") });
			}
			else
			{
				Hints.Add({ EXOLOC("ЛКМ", "LMB"), EXOLOC("Тянуть на панель", "Drag to hotbar") });
				Hints.Add({ EXOLOC("Зажать ЛКМ", "Drag LMB"), EXOLOC("Вращать превью", "Rotate preview") });
				Hints.Add({ EXOLOC("Колесо", "Wheel"), EXOLOC("Прокрутка", "Scroll") });
				Hints.Add({ EXOLOC("Esc", "Esc"), EXOLOC("Закрыть", "Close") });
			}

			const float Gap = 12.f * S;
			float X = L.LX;
			for (const FHint& H : Hints)
			{
				const float EndX = DrawKeyHint(Out, Layer, Geo, X, L.FooterCenterY, S, H.Key, H.Desc);
				if (EndX > L.RX + 2.f * S)
				{
					break;
				}
				X = EndX + Gap;
			}
		}

		void PaintContextMenu(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S) const
		{
			const FInvLayout& L = Layout;
			if (!bContextOpen || L.ContextCount <= 0)
			{
				return;
			}
			UExoInventoryComponent* Inv = GetInv();
			const FRect& M = L.ContextMenu;
			ExoUI::DrawShadow(Out, Layer, Geo, FVector2D(M.X, M.Y), FVector2D(M.W, M.H), 10.f * S, 16.f * S, 0.45f);
			ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(M.X, M.Y), FVector2D(M.W, M.H), 10.f * S, FLinearColor(0.055f, 0.062f, 0.075f, 0.97f), ExoUI::ColBorderHi, 1.f * S);

			const FExoItemStack Stack = GetSlotSafe(Inv, ContextSlot);
			const int32 BoundCell = FindHotbarCellForSlot(Inv, ContextSlot);
			const bool bAnyHover = bMouseInside;

			auto DrawItem = [&](int32 Idx, const FString& Label, bool bEnabled, bool bMarked, bool bDanger)
			{
				const FRect& R = L.ContextItems[Idx];
				const bool bHov = bAnyHover && bEnabled && R.Contains(LastMousePos);
				if (bHov)
				{
					ExoUI::DrawRounded(Out, Layer + 2, Geo, FVector2D(R.X, R.Y + 1.f * S), FVector2D(R.W, R.H - 2.f * S), 6.f * S,
						bDanger ? FLinearColor(0.93f, 0.27f, 0.27f, 0.20f) : FLinearColor(1.f, 1.f, 1.f, 0.07f));
				}
				const FLinearColor TextCol = !bEnabled ? ExoUI::ColTextFaint : (bMarked ? ExoUI::ColAccentHi : (bDanger ? FLinearColor(1.f, 0.70f, 0.64f, 1.f) : ExoUI::ColText));
				DrawTextC(Out, Layer + 3, Geo, R.X + 12.f * S, R.Y + R.H * 0.5f, Label, 12.f * S, TextCol, bMarked || bDanger, 0.0f);
				if (bMarked)
				{
					ExoUI::DrawCircle(Out, Layer + 3, Geo, FVector2D(R.R() - 12.f * S, R.Y + R.H * 0.5f), 3.f * S, ExoUI::ColAccent);
				}
			};

			const bool bHasStack = !Stack.IsEmpty();
			// Edible items (berries, mushrooms) get an "Eat" entry at the very top of the menu.
			const bool bEdible = !bHasStack ? false : ExoItems::IsEdible(Stack.ItemId);
			const int32 Base = bEdible ? 1 : 0;
			if (bEdible)
			{
				DrawItem(0, EXOLOC("Съесть", "Eat"), true, false, false);
			}
			DrawItem(Base + 0, EXOLOC("Выбросить", "Drop"), bHasStack, false, true);
			DrawItem(Base + 1, EXOLOC("Разделить", "Split"), bHasStack && Stack.Count > 1, false, false);
			ExoUI::DrawRect(Out, Layer + 2, Geo, FVector2D(M.X + 8.f * S, L.ContextSeparatorY), FVector2D(M.W - 16.f * S, 1.f * S), ExoUI::ColBorder);
			const FString Assign = EXOLOC("Назначить", "Assign");
			for (int32 c = 0; c < UExoInventoryComponent::NumHotbar; ++c)
			{
				DrawItem(Base + 2 + c, FString::Printf(TEXT("%s: %d"), *Assign, c + 1), bHasStack, BoundCell == c, false);
			}
		}

	private:
		// ---- bound UI / data ----
		TWeakObjectPtr<UExoUISubsystem> UI;
		mutable TWeakObjectPtr<UExoInventoryComponent> BoundInv;
		mutable uint32 DataRev = 0;

		// ---- pointer / hover ----
		mutable FVector2D LastMousePos = FVector2D::ZeroVector;
		mutable bool bMouseInside = false;

		// ---- tab transition ----
		mutable EExoInventoryTab LastPaintedTab = EExoInventoryTab::Inventory;
		mutable bool bHasPaintedOnce = false;
		mutable double TabFadeStart = -10.0;

		// ---- inventory tab ----
		mutable bool bInitSelectionDone = false;
		mutable int32 SelectedSlot = 0;
		mutable int32 InvFilter = 0;
		mutable float InvScrollTarget = 0.f;
		mutable float InvScrollDisp = 0.f;
		mutable int32 DragSlot = INDEX_NONE;
		mutable bool bDragCandidate = false;
		mutable bool bDragging = false;
		FVector2D DragStart = FVector2D::ZeroVector;
		mutable FVector2D DragPos = FVector2D::ZeroVector;

		// ---- context menu ----
		mutable bool bContextOpen = false;
		mutable int32 ContextSlot = INDEX_NONE;
		mutable FVector2D ContextPos = FVector2D::ZeroVector;

		// ---- scrollbar drag ----
		mutable int32 ScrollDragMode = 0;
		float ScrollDragStartY = 0.f;
		float ScrollDragStartTarget = 0.f;

		// ---- craft tab ----
		mutable FString CraftFilter;
		mutable FName SelectedRecipeId;
		mutable float CraftScrollTarget = 0.f;
		mutable float CraftScrollDisp = 0.f;
		mutable double CraftFlashTime = -10.0;
		mutable FName CraftFlashRecipe;

		// ---- build tab ----
		mutable int32 BuildFilter = 0;
		mutable FName SelectedBlockId;
		mutable float BuildScrollTarget = 0.f;
		mutable float BuildScrollDisp = 0.f;
		mutable bool bPreviewDrag = false;
		mutable FVector2D PreviewDragLast = FVector2D::ZeroVector;
		mutable float PreviewYawDeg = 38.f;
		mutable float PreviewPitchDeg = 22.f;
		mutable double PreviewAutoResumeTime = 0.0;
		mutable double PreviewLastAutoTime = 0.0;
		mutable double PreviewLastRasterTime = 0.0;
		mutable bool bPreviewDirty = true;
		mutable FName PreviewRasterBlockId;
		mutable FLinearColor PreviewRasterTint = FLinearColor::Black;

		// ---- preview texture (legacy software cube fallback, Stage 5) ----
		mutable TStrongObjectPtr<UTexture2D> PreviewTexture;
		mutable FSlateBrush PreviewBrush;
		mutable TArray<FColor> PreviewPixels;
		mutable TArray<float> PreviewZ;

		// ---- Stage 5.2: real 3D block previews (UExoBlockPreviewSubsystem render targets) ----
		mutable TWeakObjectPtr<UExoBlockPreviewSubsystem> PreviewSub;
		mutable FSlateBrush PreviewRTBrush;            // main rotating preview card (256x256 RT)
		mutable TWeakObjectPtr<UTexture> PreviewRTBrushTex;
		mutable TMap<FName, FSlateBrush> BlockThumbBrushes; // per-block 3D thumbnail brushes (128x128 RTs)

		// ---- HUD hotbar drop targets + Build-tab block drag (block row -> hotbar cell) ----
		mutable FBox2D HotbarRects[ExoUI::HotbarNumSlots];
		mutable FName BlockDragId;
		mutable bool bBlockDragCandidate = false;
		mutable bool bBlockDragging = false;
		mutable FVector2D BlockDragStart = FVector2D::ZeroVector;
		mutable FVector2D BlockDragPos = FVector2D::ZeroVector;

		// ---- cached layout / filtered views ----
		mutable double Now = 0.0;
		mutable double LastPaintTime = 0.0;
		mutable FInvLayout Layout;
		mutable FVector2D LayoutSize = FVector2D(-1.0, -1.0);
		mutable TArray<int32> InvVisibleSlots;
		mutable TArray<const FExoCraftRecipe*> CraftVisible;
		mutable TArray<const FExoBlockDef*> BuildVisible;
	};

	// ====================================================================================================================
	// QA hooks (harmless console variables used for automated screenshots; never touched by gameplay code)
	// ====================================================================================================================
	int32 GQAInvOpen = 0;
	int32 GQAInvTab = 0;
	FString GQAInvLang;
	FString GQAInvGive;

	UExoUISubsystem* QA_GetUI()
	{
		if (!GEngine)
		{
			return nullptr;
		}
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			UWorld* World = Ctx.World();
			if (World && (Ctx.WorldType == EWorldType::Game || Ctx.WorldType == EWorldType::PIE))
			{
				if (UExoUISubsystem* U = UExoUISubsystem::Get(World))
				{
					return U;
				}
			}
		}
		return nullptr;
	}

	void QA_InvOpenChanged(IConsoleVariable* Var)
	{
		if (Var->GetInt() <= 0)
		{
			return;
		}
		if (UExoUISubsystem* U = QA_GetUI())
		{
			if (U->GetState() == EExoUIState::Gameplay)
			{
				U->OpenInventory((EExoInventoryTab)FMath::Clamp(GQAInvTab, 0, 2));
			}
		}
	}

	void QA_InvTabChanged(IConsoleVariable* Var)
	{
		GQAInvTab = FMath::Clamp(Var->GetInt(), 0, 2);
		if (UExoUISubsystem* U = QA_GetUI())
		{
			if (U->IsInventoryOpen())
			{
				U->SetInventoryTab((EExoInventoryTab)GQAInvTab);
			}
		}
	}

	void QA_InvLangChanged(IConsoleVariable* Var)
	{
		const FString L = Var->GetString().TrimStartAndEnd();
		if (L.Equals(TEXT("en"), ESearchCase::IgnoreCase))
		{
			ExoLoc::SetLanguage(EExoLanguage::English);
		}
		else if (L.Equals(TEXT("ru"), ESearchCase::IgnoreCase))
		{
			ExoLoc::SetLanguage(EExoLanguage::Russian);
		}
	}

	void QA_InvGiveChanged(IConsoleVariable* Var)
	{
		const FString Spec = Var->GetString().TrimStartAndEnd();
		if (Spec.IsEmpty())
		{
			return;
		}
		FString ItemId = Spec;
		FString CountStr;
		if (!Spec.Split(TEXT(":"), &ItemId, &CountStr))
		{
			Spec.Split(TEXT(" "), &ItemId, &CountStr);
		}
		ItemId = ItemId.TrimStartAndEnd();
		int32 Count = CountStr.IsEmpty() ? 1 : FCString::Atoi(*CountStr);
		Count = FMath::Clamp(Count, 1, 999);
		if (ItemId.IsEmpty())
		{
			return;
		}
		if (UExoUISubsystem* U = QA_GetUI())
		{
			if (AExoPlayerController* PC = U->GetExoPC())
			{
				if (UExoInventoryComponent* Inv = PC->GetInventory())
				{
					// Server-authoritative grant (works on host / standalone); QA only, never called by UI logic.
					Inv->GrantItem(FName(*ItemId), Count);
				}
			}
		}
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Deferred QA script runner: lets automated runs drive the window via "-ExecCmds=Exo.UI.QAInvScript ..."
	// (the command runs at engine start, before the world/UI exist, so the steps are executed on the core ticker
	// once gameplay is active). QA-only; never touched by normal gameplay code.
	// ---------------------------------------------------------------------------------------------------------------
	FString GQAInvScript;
	TArray<FString> GQASteps;
	int32 GQAStepIndex = 0;
	double GQANextStepTime = 0.0;
	double GQAStartTime = 0.0;
	FTSTicker::FDelegateHandle GQATickerHandle;

	void QA_StopScript()
	{
		if (GQATickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(GQATickerHandle);
			GQATickerHandle.Reset();
		}
	}

	bool QA_ScriptTick(float DeltaTime)
	{
		const double TNow = FPlatformTime::Seconds();
		if (TNow - GQAStartTime > 240.0)
		{
			QA_StopScript();
			return false;
		}
		UExoUISubsystem* U = QA_GetUI();
		if (!U || U->GetState() != EExoUIState::Gameplay)
		{
			return true; // world/UI not ready yet
		}
		if (TNow < GQANextStepTime)
		{
			return true;
		}
		if (GQAStepIndex >= GQASteps.Num())
		{
			QA_StopScript();
			return false;
		}
		const FString Step = GQASteps[GQAStepIndex];
		FString Cmd = Step;
		FString Args;
		Step.Split(TEXT(" "), &Cmd, &Args);
		Cmd = Cmd.ToLower();
		Args = Args.TrimStartAndEnd();

		AExoPlayerController* PC = U->GetExoPC();
		UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
		double Delay = 0.08;

		if (Cmd == TEXT("wait"))
		{
			Delay = FMath::Max(0.0, FCString::Atof(*Args));
		}
		else if (Cmd == TEXT("open"))
		{
			U->OpenInventory((EExoInventoryTab)FMath::Clamp(FCString::Atoi(*Args), 0, 2));
			Delay = 0.35;
		}
		else if (Cmd == TEXT("close"))
		{
			U->CloseInventory();
			Delay = 0.25;
		}
		else if (Cmd == TEXT("tab"))
		{
			U->SetInventoryTab((EExoInventoryTab)FMath::Clamp(FCString::Atoi(*Args), 0, 2));
			Delay = 0.3;
		}
		else if (Cmd == TEXT("lang"))
		{
			ExoLoc::SetLanguage(Args.StartsWith(TEXT("en"), ESearchCase::IgnoreCase) ? EExoLanguage::English : EExoLanguage::Russian);
			Delay = 0.15;
		}
		else if (Cmd == TEXT("bfilter"))
		{
			// Build tab category chip: 0 all, 1 Construction, 2 Storage, 3 Production, 4 Energy, 5 Control, 6 Movement.
			GQABuildFilterOverride = FMath::Clamp(FCString::Atoi(*Args), 0, (int32)EExoBlockCategory::Movement + 1);
			Delay = 0.25;
		}
		else if (Cmd == TEXT("bselect"))
		{
			// Select a block id in the Build tab (e.g. "bselect solar_panel").
			GQABuildSelectOverride = Args;
			Delay = 0.35;
		}
		else if (Cmd == TEXT("mark"))
		{
			// QA sync marker for external screenshot drivers ("ExoUI QA: MARK <name>").
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: MARK %s"), *Args);
			Delay = 0.05;
		}
		else if (Cmd == TEXT("give"))
		{
			if (!Inv)
			{
				return true; // wait for the inventory component
			}
			FString IdPart = Args;
			FString CountPart;
			if (!Args.Split(TEXT(":"), &IdPart, &CountPart))
			{
				Args.Split(TEXT(" "), &IdPart, &CountPart);
			}
			IdPart = IdPart.TrimStartAndEnd();
			const int32 Count = CountPart.IsEmpty() ? 1 : FCString::Atoi(*CountPart);
			if (!IdPart.IsEmpty())
			{
				Inv->GrantItem(FName(*IdPart), FMath::Clamp(Count, 1, 999));
			}
			Delay = 0.2;
		}
		GQAStepIndex++;
		GQANextStepTime = TNow + Delay;
		return true;
	}

	void QA_StartScript(const FString& Script)
	{
		QA_StopScript();
		GQASteps.Reset();
		Script.ParseIntoArray(GQASteps, TEXT(";"), true);
		for (FString& S : GQASteps)
		{
			S.TrimStartAndEndInline();
		}
		GQASteps.RemoveAll([](const FString& S) { return S.IsEmpty(); });
		GQAStepIndex = 0;
		GQANextStepTime = 0.0;
		GQAStartTime = FPlatformTime::Seconds();
		if (GQASteps.Num() > 0)
		{
			GQATickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&QA_ScriptTick), 0.0f);
		}
	}

	void QA_ScriptChanged(IConsoleVariable* Var)
	{
		const FString S = Var->GetString().TrimStartAndEnd();
		if (!S.IsEmpty())
		{
			QA_StartScript(S);
		}
	}

	FAutoConsoleVariableRef GCVarQAInvOpen(TEXT("Exo.UI.QAInvOpen"), GQAInvOpen, TEXT("QA hook: set to 1 to open the inventory window (tab from Exo.UI.QAInvTab)."), FConsoleVariableDelegate::CreateStatic(&QA_InvOpenChanged));
	FAutoConsoleVariableRef GCVarQAInvTab(TEXT("Exo.UI.QAInvTab"), GQAInvTab, TEXT("QA hook: 0=Inventory, 1=Craft, 2=Build (applied live while the inventory is open)."), FConsoleVariableDelegate::CreateStatic(&QA_InvTabChanged));
	FAutoConsoleVariableRef GCVarQAInvLang(TEXT("Exo.UI.QAInvLang"), GQAInvLang, TEXT("QA hook: 'ru' or 'en' switches the UI language live."), FConsoleVariableDelegate::CreateStatic(&QA_InvLangChanged));
	FAutoConsoleVariableRef GCVarQAInvGive(TEXT("Exo.UI.QAInvGive"), GQAInvGive, TEXT("QA hook: 'item_id:count' grants items through the authoritative inventory component (host/standalone)."), FConsoleVariableDelegate::CreateStatic(&QA_InvGiveChanged));
	FAutoConsoleVariableRef GCVarQAInvScript(TEXT("Exo.UI.QAInvScript"), GQAInvScript, TEXT("QA hook: ';'-separated deferred script (wait <s>, open <tab>, close, tab <n>, lang ru|en, give <item>:<count>)."), FConsoleVariableDelegate::CreateStatic(&QA_ScriptChanged));
}

using namespace ExoInventoryPrivate;

namespace ExoUI
{
	TSharedRef<SWidget> CreateInventoryWidget(UExoUISubsystem* UISubsystem)
	{
		return SNew(SExoInventory, UISubsystem);
	}
}
