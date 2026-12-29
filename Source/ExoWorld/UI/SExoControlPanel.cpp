// ExoWorld UI — Stage 5 structure control panel modal (Agent UI).
// One custom-painted SLeafWidget fills the viewport and draws the centred dark-glass window (≈1160×660·S):
//   header  : orange gear icon + "Панель управления" + "Постройка #id · Сетка 1 м/0.25 м" + close ×
//   sidebar : structure power summary card (generation / consumption / batteries / balance) + list of functional blocks
//   right   : selected block header (name, family/state, ON/OFF toggle) + device-specific controls:
//             Solar / Battery / Refiner / Assembler (queue + recipe picker) / Container (filter) / Conveyor (network)
//             + compact player inventory column (48 slots, 8×6) with drag & drop between machine/container slots and
//             the player inventory (MoveItem requests through UExoConstructionSubsystem::SendRequest).
// All data is read live from UExoConstructionSubsystem::FindStructure in OnPaint (no subscriptions; one repaint per
// frame while open). Text goes through EXOLOC(Ru, En). Requests never mutate replicated state directly.
#include "UI/ExoUIWidgets.h"
#include "UI/ExoUISubsystem.h"
#include "UI/ExoUIStyle.h"
#include "UI/ExoLocalization.h"

#include "Character/ExoPlayerController.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoItemNetwork.h"
#include "Core/ExoLog.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"

#include "Widgets/SLeafWidget.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Clipping.h"
#include "Rendering/DrawElements.h"
#include "Engine/World.h"

// Named namespace (not anonymous) so unity builds never collide with the other UI translation units' helpers
// (SExoInventory.cpp defines the same FRect / WithA / DrawTextC helpers in the same unity blob).
namespace ExoControlPanelPrivate
{
	// ====================================================================================================================
	// Small helpers
	// ====================================================================================================================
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

	float DrawTextC(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Text, float SizePx, const FLinearColor& Color, bool bBold = false, float AlignX = 0.0f)
	{
		if (Text.IsEmpty())
		{
			return 0.f;
		}
		const FVector2D M = ExoUI::MeasureText(Text, SizePx, bBold);
		ExoUI::DrawText(Out, Layer, Geo, FVector2D(X, CenterY - (float)M.Y * 0.5f), Text, SizePx, Color, bBold, AlignX, false);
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
		}
	}

	FString FmtNum(float V, int32 MaxDec = 1)
	{
		if (!FMath::IsFinite(V))
		{
			return TEXT("0");
		}
		const float Rounded = FMath::RoundToFloat(V * 100.f) / 100.f;
		FString S;
		if (MaxDec <= 0 || FMath::Abs(Rounded - FMath::RoundToFloat(Rounded)) < 0.005f)
		{
			S = FString::Printf(TEXT("%d"), FMath::RoundToInt(Rounded));
		}
		else if (MaxDec == 1)
		{
			S = FString::Printf(TEXT("%.1f"), Rounded);
		}
		else
		{
			S = FString::Printf(TEXT("%.2f"), Rounded);
		}
		if (S.Contains(TEXT(".")))
		{
			while (S.EndsWith(TEXT("0")))
			{
				S.LeftChopInline(1);
			}
			if (S.EndsWith(TEXT(".")))
			{
				S.LeftChopInline(1);
			}
		}
		if (S == TEXT("-0"))
		{
			S = TEXT("0");
		}
		return S;
	}

	FString FmtW(float W)
	{
		return FString::Printf(TEXT("%s %s"), *FmtNum(W, 1), *EXOLOC("Вт", "W"));
	}

	FString FmtWh(float Wh)
	{
		return FString::Printf(TEXT("%s %s"), *FmtNum(Wh, 1), *EXOLOC("Вт·ч", "Wh"));
	}

	FString SignedW(float W)
	{
		if (W > 0.05f)
		{
			return FString(TEXT("+")) + FmtW(W);
		}
		if (W < -0.05f)
		{
			return FString(TEXT("-")) + FmtW(-W);
		}
		return FmtW(0.f);
	}

	FString FormatDims(const FIntVector& Cells, float CellMeters)
	{
		return FString::Printf(TEXT("%s×%s×%s %s"), *FmtNum(Cells.X * CellMeters, 2), *FmtNum(Cells.Y * CellMeters, 2), *FmtNum(Cells.Z * CellMeters, 2), *EXOLOC("м", "m"));
	}

	/** 1 = solar, 2 = battery, 3 = refiner, 4 = assembler (regular + advanced), 5 = container, 6 = pipe, 7 = generic functional. */
	int32 DeviceKindOf(const FExoBlockDef& Def)
	{
		if (Def.Family == EExoBlockFamily::Refiner)
		{
			return 3;
		}
		if (Def.Family == EExoBlockFamily::Assembler || Def.Family == EExoBlockFamily::AssemblerAdvanced)
		{
			return 4;
		}
		if (Def.bGeneratesPower || Def.Family == EExoBlockFamily::Solar)
		{
			return 1;
		}
		if (Def.bStoresPower || Def.Family == EExoBlockFamily::Battery)
		{
			return 2;
		}
		if (Def.Family == EExoBlockFamily::Container)
		{
			return 5;
		}
		if (Def.bIsPipe || Def.Family == EExoBlockFamily::Pipe)
		{
			return 6;
		}
		if (Def.bStoresItems && Def.OutputSlots == 0 && !Def.bConsumesPower)
		{
			return 5;
		}
		return 7;
	}

	FString FamilyLabel(EExoBlockFamily F)
	{
		switch (F)
		{
		case EExoBlockFamily::Block:     return EXOLOC("Блок", "Block");
		case EExoBlockFamily::Wall:      return EXOLOC("Стена", "Wall");
		case EExoBlockFamily::Floor:     return EXOLOC("Пол", "Floor");
		case EExoBlockFamily::Ceiling:   return EXOLOC("Потолок", "Ceiling");
		case EExoBlockFamily::Corner:    return EXOLOC("Угол", "Corner");
		case EExoBlockFamily::Stairs:    return EXOLOC("Ступени", "Stairs");
		case EExoBlockFamily::Slope:     return EXOLOC("Скат", "Slope");
		case EExoBlockFamily::Frame:     return EXOLOC("Каркас", "Frame");
		case EExoBlockFamily::Pipe:      return EXOLOC("Трубопровод", "Pipe");
		case EExoBlockFamily::Container: return EXOLOC("Контейнер", "Container");
		case EExoBlockFamily::Battery:   return EXOLOC("Аккумулятор", "Battery");
		case EExoBlockFamily::Solar:     return EXOLOC("Солнечная панель", "Solar panel");
		case EExoBlockFamily::Refiner:   return EXOLOC("Переработчик", "Refiner");
		case EExoBlockFamily::Assembler:         return EXOLOC("Сборщик", "Assembler");
		case EExoBlockFamily::AssemblerAdvanced: return EXOLOC("Продвинутый сборщик", "Advanced assembler");
		case EExoBlockFamily::WindTurbine:       return EXOLOC("Ветрогенератор", "Wind turbine");
		case EExoBlockFamily::HydroTurbine:      return EXOLOC("Гидрогенератор", "Hydro generator");
		case EExoBlockFamily::BasePanel:         return EXOLOC("Панель управления базой", "Base control panel");
		default:                                 return EXOLOC("Устройство", "Device");
		}
	}

	FString FilterLabel(EExoItemFilter F)
	{
		switch (F)
		{
		case EExoItemFilter::All:        return EXOLOC("Все", "All");
		case EExoItemFilter::Ores:       return EXOLOC("Руды", "Ores");
		case EExoItemFilter::Ingots:     return EXOLOC("Слитки", "Ingots");
		case EExoItemFilter::Components: return EXOLOC("Компоненты", "Components");
		case EExoItemFilter::Tools:      return EXOLOC("Инструменты", "Tools");
		default:                         return EXOLOC("Прочее", "Misc");
		}
	}

	FString MachineStateLabel(EExoMachineState State)
	{
		switch (State)
		{
		case EExoMachineState::Working:    return EXOLOC("Работает", "Working");
		case EExoMachineState::Idle:       return EXOLOC("Ожидание", "Idle");
		case EExoMachineState::NoPower:    return EXOLOC("Нет энергии", "No power");
		case EExoMachineState::NoInput:    return EXOLOC("Нет сырья", "No input");
		case EExoMachineState::OutputFull: return EXOLOC("Выход заполнен", "Output full");
		case EExoMachineState::Blocked:    return EXOLOC("Заблокировано", "Blocked");
		case EExoMachineState::Off:
		default:                           return EXOLOC("Выключено", "Off");
		}
	}

	FLinearColor MachineStateColor(EExoMachineState State)
	{
		switch (State)
		{
		case EExoMachineState::Working:    return ExoUI::ColGreen;
		case EExoMachineState::Idle:
		case EExoMachineState::NoInput:    return ExoUI::ColStatOrange;
		case EExoMachineState::NoPower:
		case EExoMachineState::OutputFull:
		case EExoMachineState::Blocked:    return ExoUI::ColRed;
		case EExoMachineState::Off:
		default:                           return ExoUI::ColTextFaint;
		}
	}

	struct FStateInfo
	{
		FLinearColor Color = FLinearColor(0.68f, 0.70f, 0.74f, 1.f);
		FString Label;
		FString Power;
	};

	FStateInfo StateOfBlock(const FExoStructure& S, int32 BlockIndex)
	{
		FStateInfo Out;
		if (!S.Blocks.IsValidIndex(BlockIndex))
		{
			Out.Label = EXOLOC("Нет данных", "No data");
			return Out;
		}
		const FExoBlockInstance& B = S.Blocks[BlockIndex];
		const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
		if (!Def)
		{
			Out.Label = EXOLOC("Неизвестный блок", "Unknown block");
			return Out;
		}
		if (!B.IsComplete())
		{
			Out.Color = ExoUI::ColTextFaint;
			Out.Label = EXOLOC("Не достроено", "Incomplete");
			return Out;
		}
		if (!B.bEnabled)
		{
			Out.Color = ExoUI::ColTextFaint;
			Out.Label = EXOLOC("Выключено", "Off");
			Out.Power = FmtW(0.f);
			return Out;
		}
		switch (DeviceKindOf(*Def))
		{
		case 1:
			Out.Color = B.OutPowerW > 0.5f ? ExoUI::ColGreen : ExoUI::ColStatOrange;
			Out.Label = B.OutPowerW > 0.5f ? EXOLOC("Работает", "Working") : EXOLOC("Ночь", "Night");
			Out.Power = FmtW(B.OutPowerW);
			break;
		case 2:
			if (B.ChargeW > 0.5f)
			{
				Out.Color = ExoUI::ColGreen;
				Out.Label = EXOLOC("Заряд", "Charging");
				Out.Power = FmtW(B.ChargeW);
			}
			else if (B.DischargeW > 0.5f)
			{
				Out.Color = ExoUI::ColStatOrange;
				Out.Label = EXOLOC("Разряд", "Discharging");
				Out.Power = FmtW(B.DischargeW);
			}
			else
			{
				Out.Color = ExoUI::ColTextDim;
				Out.Label = EXOLOC("Ожидание", "Idle");
				Out.Power = FmtW(0.f);
			}
			break;
		case 3:
		case 4:
		{
			const float UseW = B.MachineState == EExoMachineState::Working
				? (B.InPowerW > 0.05f ? B.InPowerW : (B.RequestedPowerW > 0.f ? B.RequestedPowerW : Def->PowerUseW))
				: 0.f;
			Out.Color = MachineStateColor(B.MachineState);
			Out.Label = MachineStateLabel(B.MachineState);
			Out.Power = FmtW(UseW);
			break;
		}
		case 5:
		{
			int32 Used = 0;
			for (const FExoItemStack& St : B.InputItems)
			{
				if (!St.IsEmpty())
				{
					++Used;
				}
			}
			Out.Color = ExoUI::ColGreen;
			Out.Label = EXOLOC("Хранилище", "Storage");
			Out.Power = FString::Printf(TEXT("%d/%d"), Used, Def->InputSlots);
			break;
		}
		case 6:
			Out.Color = ExoUI::ColGreen;
			Out.Label = EXOLOC("Сеть", "Network");
			break;
		default:
			Out.Color = ExoUI::ColGreen;
			Out.Label = EXOLOC("Работает", "Working");
			break;
		}
		return Out;
	}

	bool IsPanelBlock(const FExoStructure& S, int32 BlockIndex)
	{
		if (!S.Blocks.IsValidIndex(BlockIndex))
		{
			return false;
		}
		const FExoBlockInstance& B = S.Blocks[BlockIndex];
		if (!B.IsComplete())
		{
			return false;
		}
		const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
		return Def && (Def->bFunctional || Def->bStoresItems);
	}

	FString JoinIngredients(const TArray<FExoCraftIngredient>& Ings)
	{
		FString Out;
		for (int32 i = 0; i < Ings.Num(); ++i)
		{
			if (i > 0)
			{
				Out += TEXT(" + ");
			}
			Out += FString::Printf(TEXT("%d× %s"), FMath::Max(1, Ings[i].Count), *ExoItems::DisplayName(Ings[i].ItemId));
		}
		return Out;
	}

	FRect QueueBtnRect(const FRect& Row, float S, int32 Which)
	{
		// Which: 0 = up, 1 = down, 2 = cancel
		const float Btn = 20.f * S;
		const float Right = Row.R() - 4.f * S - (float)Which * (Btn + 4.f * S);
		return FRect(Right - Btn, Row.Y + (Row.H - Btn) * 0.5f, Btn, Btn);
	}

	// ====================================================================================================================
	// Layout (recomputed from LocalSize on every paint / mouse event; shared by painting and hit-testing)
	// ====================================================================================================================
	struct FSlotVis
	{
		FRect Rect;
		int32 Inv = -1;  // 0 = block input / container storage, 1 = block output, 2 = player inventory
		int32 Slot = -1;
	};

	struct FChipVis
	{
		FRect Rect;
		FString Label;
		int32 Value = 0;
	};

	struct FCPLayout
	{
		float S = 1.f;
		FVector2D Size = FVector2D::ZeroVector;
		FRect Panel;
		FRect CloseBtn;
		FVector2D HeaderIcon = FVector2D::ZeroVector;
		// sidebar
		FRect Sidebar;
		FRect PowerCard;
		FRect ListView;
		float RowH = 46.f, RowStride = 50.f, ListMaxScroll = 0.f;
		// right card
		FRect RightCard;
		int32 Selected = INDEX_NONE;
		FVector2D BlockIcon = FVector2D::ZeroVector;
		FRect ToggleBtn;
		bool bHasToggle = false;
		int32 Device = 0;
		// device content rects
		FRect CardA, CardB, CardC, CardD;
		FRect BarA, BarB;
		FRect FilterRow;     // battery mode row / container filter row (label + chips)
		FRect QueueView;
		FRect QueueClearBtn;
		FRect PickerView;
		float QueueRowH = 26.f, QueueRowStride = 30.f, QueueMaxScroll = 0.f;
		float PickerRowH = 32.f, PickerRowStride = 36.f, PickerMaxScroll = 0.f;
		int32 PickerCols = 2;
		float PickerColW = 238.f;
		FRect StorageView;
		FVector2D InfoTextPos = FVector2D::ZeroVector;
		float InfoTextW = 0.f;
		FVector2D InputGridPos = FVector2D::ZeroVector;
		FVector2D OutputGridPos = FVector2D::ZeroVector;
		int32 InputCols = 0;
		int32 OutputCols = 0;
		float SlotCell = 46.f, SlotGap = 4.f;
		// player column
		FRect InvCol;
		FVector2D PlayerGridPos = FVector2D::ZeroVector;
		// slots + chips
		TArray<FSlotVis> Slots;
		TArray<FChipVis> Chips;
		int32 ActiveChip = -1;
		// scroll (clamped copies)
		float SideScroll = 0.f, QueueScroll = 0.f, PickerScroll = 0.f;
		// footer
		float FooterSepY = 0.f, FooterCY = 0.f;
	};

	// ====================================================================================================================
	// SExoControlPanel
	// ====================================================================================================================
	class SExoControlPanel : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SExoControlPanel) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, UExoUISubsystem* InUI)
		{
			UI = InUI;
			SetCanTick(true);
		}

		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(1920.0, 1080.0); }
		virtual bool SupportsKeyboardFocus() const override { return true; }

		// ------------------------------------------------------------------------------------------------------------
		// Tick: live data → auto-close on invalid structure, keep selection valid, repaint every frame
		// ------------------------------------------------------------------------------------------------------------
		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U || !U->IsControlPanelOpen())
			{
				return;
			}
			UExoConstructionSubsystem* Con = GetCon();
			TSharedPtr<FExoStructure> S = Con ? Con->FindStructure(U->GetControlPanelStructureId()) : nullptr;
			if (!S.IsValid())
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: control panel auto-closed (structure %d no longer exists)."), U->GetControlPanelStructureId());
				ResetDrag();
				U->CloseControlPanel();
				return;
			}
			if (!IsPanelBlock(*S, U->GetControlPanelBlockIndex()))
			{
				// Selected block was removed or is no longer functional: fall back to the nearest functional block.
				int32 NewSel = INDEX_NONE;
				FVector ViewLoc = FVector::ZeroVector;
				FRotator ViewRot = FRotator::ZeroRotator;
				if (AExoPlayerController* PC = GetPC())
				{
					PC->GetPlayerViewPoint(ViewLoc, ViewRot);
				}
				const int32 Nearest = Con->FindNearestFunctionalBlock(S->Id, ViewLoc);
				if (IsPanelBlock(*S, Nearest))
				{
					NewSel = Nearest;
				}
				else
				{
					for (int32 i = 0; i < S->Blocks.Num(); ++i)
					{
						if (IsPanelBlock(*S, i))
						{
							NewSel = i;
							break;
						}
					}
				}
				if (NewSel != INDEX_NONE)
				{
					QueueScroll = 0.f;
					PickerScroll = 0.f;
					ResetDrag();
					U->SetControlPanelBlock(NewSel);
				}
				else
				{
					UE_LOG(LogExoWorld, Log, TEXT("ExoUI: control panel auto-closed (no functional blocks left in structure %d)."), S->Id);
					ResetDrag();
					U->CloseControlPanel();
					return;
				}
			}
			// One repaint per frame while open: every value (power, progress, inventories) is live.
			Invalidate(EInvalidateWidgetReason::Paint);
		}

		// ------------------------------------------------------------------------------------------------------------
		// OnPaint
		// ------------------------------------------------------------------------------------------------------------
		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
			UExoUISubsystem* U = UI.Get();
			if (!U || !U->IsControlPanelOpen() || LocalSize.X < 8.f || LocalSize.Y < 8.f)
			{
				return LayerId;
			}
			UExoConstructionSubsystem* Con = GetCon();
			TSharedPtr<FExoStructure> Struct = Con ? Con->FindStructure(U->GetControlPanelStructureId()) : nullptr;
			if (!Struct.IsValid())
			{
				return LayerId;
			}
			ExoBlocks::EnsureInit();
			ExoItems::EnsureInit();
			ExoIndustry::EnsureInit();

			ComputeLayout(LocalSize);
			const FCPLayout& L = Layout;
			const float S = L.S;
			const int32 L0 = LayerId;
			const int32 LB = L0 + 1; // shapes
			const int32 LT = L0 + 2; // text / icons
			const FLinearColor TextMain = ExoUI::ColText;

			// ---- window -------------------------------------------------------------------------------------------
			ExoUI::DrawShadow(OutDrawElements, L0, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 16.f * S, 20.f * S, 0.42f);
			ExoUI::DrawRounded(OutDrawElements, L0 + 1, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 16.f * S,
				FLinearColor(0.050f, 0.056f, 0.066f, 0.92f), ExoUI::ColBorder, 1.f * S);
			ExoUI::DrawRounded(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.Panel.X + 20.f * S, L.Panel.Y + 1.f * S), FVector2D(L.Panel.W - 40.f * S, 1.f * S), 0.5f * S, FLinearColor(1.f, 1.f, 1.f, 0.08f));

			// ---- header -------------------------------------------------------------------------------------------
			ExoUI::DrawIcon(OutDrawElements, L0 + 3, AllottedGeometry, L.HeaderIcon, 22.f * S, FName(TEXT("gear")), ExoUI::ColAccent, 2.0f);
			const FString Title = EXOLOC("Панель управления", "Control Panel");
			const float TitleX = L.Panel.X + 52.f * S;
			const float HeaderCY = L.Panel.Y + 28.f * S;
			const float TitleW = DrawTextC(OutDrawElements, L0 + 3, AllottedGeometry, TitleX, HeaderCY, Title, 18.f * S, TextMain, true);
			const FString GridTxt = Struct->GridKind == 0 ? EXOLOC("Сетка 1 м", "1 m grid") : EXOLOC("Сетка 0.25 м", "0.25 m grid");
			const FString InfoTxt = FString::Printf(TEXT("%s #%d · %s"), *EXOLOC("Постройка", "Structure"), Struct->Id, *GridTxt);
			{
				const float InfoX = TitleX + TitleW + 16.f * S;
				const float MaxW = L.CloseBtn.X - 14.f * S - InfoX;
				if (MaxW > 40.f * S)
				{
					DrawTextC(OutDrawElements, L0 + 3, AllottedGeometry, InfoX, HeaderCY + 0.5f * S, ExoUI::Ellipsize(InfoTxt, 12.f * S, false, MaxW), 12.f * S, ExoUI::ColTextDim, false);
				}
			}
			const bool bCloseHover = bMouseInside && L.CloseBtn.Contains(LastMousePos);
			if (bCloseHover)
			{
				ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(L.CloseBtn.X, L.CloseBtn.Y), FVector2D(L.CloseBtn.W, L.CloseBtn.H), 8.f * S, ExoUI::ColSlotHi, ExoUI::ColBorderHi, 1.f * S);
			}
			ExoUI::DrawIcon(OutDrawElements, L0 + 4, AllottedGeometry, L.CloseBtn.Center(), 14.f * S, FName(TEXT("close")), bCloseHover ? ExoUI::ColText : ExoUI::ColTextDim, 1.8f);
			ExoUI::DrawRect(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.Panel.X + 18.f * S, L.FooterSepY), FVector2D(L.Panel.W - 36.f * S, 1.f * S), ExoUI::ColBorder);

			// ---- sidebar ------------------------------------------------------------------------------------------
			PaintPowerCard(OutDrawElements, L0 + 3, AllottedGeometry, *Struct);
			PaintSidebarList(OutDrawElements, L0 + 3, AllottedGeometry, *Struct);

			// ---- right card ---------------------------------------------------------------------------------------
			ExoUI::DrawRounded(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.RightCard.X, L.RightCard.Y), FVector2D(L.RightCard.W, L.RightCard.H), 12.f * S,
				FLinearColor(0.066f, 0.073f, 0.086f, 0.72f), ExoUI::ColBorder, 1.f * S);

			const int32 Sel = L.Selected;
			const FExoBlockInstance* SelBlock = nullptr;
			const FExoBlockDef* SelDef = nullptr;
			if (Sel != INDEX_NONE && Struct->Blocks.IsValidIndex(Sel))
			{
				SelBlock = &Struct->Blocks[Sel];
				SelDef = ExoBlocks::Find(SelBlock->DefId);
			}
			if (SelBlock && SelDef)
			{
				const FStateInfo St = StateOfBlock(*Struct, Sel);

				// header of the selected block
				ExoUI::DrawItemIcon(OutDrawElements, LT, AllottedGeometry, L.BlockIcon, 34.f * S, SelDef->IconId, SelDef->Tint, 1.f);
				const float NameX = L.BlockIcon.X + 28.f * S;
				const FString BlockName = ExoBlocks::DisplayName(SelDef->Id);
				DrawTextC(OutDrawElements, LT + 1, AllottedGeometry, NameX, L.RightCard.Y + 16.f * S + 13.f * S, ExoUI::Ellipsize(BlockName, 16.f * S, true, L.ToggleBtn.X - 12.f * S - NameX), 16.f * S, TextMain, true);
				{
					const float SubY = L.RightCard.Y + 16.f * S + 36.f * S;
					ExoUI::DrawCircle(OutDrawElements, LT, AllottedGeometry, FVector2D(NameX + 4.f * S, SubY), 3.6f * S, St.Color);
					const FString SubTxt = FString::Printf(TEXT("%s · %s%s%s"), *FamilyLabel(SelDef->Family), *St.Label, St.Power.IsEmpty() ? TEXT("") : TEXT(" · "), *St.Power);
					DrawTextC(OutDrawElements, LT + 1, AllottedGeometry, NameX + 14.f * S, SubY, ExoUI::Ellipsize(SubTxt, 11.5f * S, false, L.ToggleBtn.X - 12.f * S - NameX - 14.f * S), 11.5f * S, St.Color, false);
				}
				if (L.bHasToggle)
				{
					const bool bOn = SelBlock->bEnabled;
					const bool bHover = bMouseInside && L.ToggleBtn.Contains(LastMousePos);
					if (bOn)
					{
						ExoUI::DrawRounded(OutDrawElements, LT, AllottedGeometry, FVector2D(L.ToggleBtn.X, L.ToggleBtn.Y), FVector2D(L.ToggleBtn.W, L.ToggleBtn.H), 8.f * S,
							bHover ? ExoUI::ColAccentHi : ExoUI::ColAccent, ExoUI::ColAccentHi, 1.f * S);
					}
					else
					{
						ExoUI::DrawRounded(OutDrawElements, LT, AllottedGeometry, FVector2D(L.ToggleBtn.X, L.ToggleBtn.Y), FVector2D(L.ToggleBtn.W, L.ToggleBtn.H), 8.f * S,
							bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * S);
					}
					// power dot + label
					const FLinearColor TxtCol = bOn ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : ExoUI::ColTextDim;
					const FString ToggleTxt = bOn ? EXOLOC("ВКЛ", "ON") : EXOLOC("ВЫКЛ", "OFF");
					const float TxtW = (float)ExoUI::MeasureText(ToggleTxt, 11.5f * S, true).X;
					const float GroupW = 8.f * S + 6.f * S + TxtW;
					const float GX = L.ToggleBtn.X + (L.ToggleBtn.W - GroupW) * 0.5f;
					const float GCY = L.ToggleBtn.Y + L.ToggleBtn.H * 0.5f;
					ExoUI::DrawCircle(OutDrawElements, LT + 1, AllottedGeometry, FVector2D(GX + 4.f * S, GCY), 3.4f * S, TxtCol);
					DrawTextC(OutDrawElements, LT + 1, AllottedGeometry, GX + 14.f * S, GCY, ToggleTxt, 11.5f * S, TxtCol, true);
				}

				// vertical separator between the device column and the player inventory column
				ExoUI::DrawRect(OutDrawElements, LB, AllottedGeometry, FVector2D(L.InvCol.X - 7.f * S, L.RightCard.Y + 74.f * S), FVector2D(1.f * S, L.RightCard.H - 90.f * S), FLinearColor(1.f, 1.f, 1.f, 0.07f));

				// device content (clipped to the content region)
				{
					const float ClipX = L.RightCard.X + 8.f * S;
					const float ClipY = L.RightCard.Y + 66.f * S;
					const float ClipW = FMath::Max(4.f, (L.InvCol.X - 16.f * S) - ClipX);
					const float ClipH = FMath::Max(4.f, L.RightCard.B() - 8.f * S - ClipY);
					OutDrawElements.PushClip(FSlateClippingZone(AllottedGeometry.ToPaintGeometry(FVector2D(ClipW, ClipH), FSlateLayoutTransform(FVector2D(ClipX, ClipY)))));
					PaintDevice(OutDrawElements, L0 + 3, AllottedGeometry, *Struct, Sel, *SelBlock, *SelDef, St);
					OutDrawElements.PopClip();
				}

				// player inventory column
				PaintPlayerColumn(OutDrawElements, L0 + 3, AllottedGeometry);
			}
			else
			{
				DrawTextC(OutDrawElements, LT, AllottedGeometry, L.RightCard.Center().X, L.RightCard.Center().Y, EXOLOC("Выберите устройство слева", "Select a device on the left"), 13.f * S, ExoUI::ColTextDim, false, 0.5f);
				PaintPlayerColumn(OutDrawElements, L0 + 3, AllottedGeometry);
			}

			// ---- footer hints -------------------------------------------------------------------------------------
			{
				struct FHint { FString Key; FString Desc; };
				const FHint Hints[4] = {
					{ TEXT("Esc"), EXOLOC("Закрыть", "Close") },
					{ EXOLOC("ЛКМ", "LMB"), EXOLOC("Перетащить", "Drag & drop") },
					{ EXOLOC("Ctrl+ЛКМ", "Ctrl+LMB"), EXOLOC("Разделить", "Split") },
					{ EXOLOC("Колесо", "Wheel"), EXOLOC("Прокрутка", "Scroll") },
				};
				float X = L.Panel.X + 22.f * S;
				for (const FHint& H : Hints)
				{
					const float EndX = DrawKeyHint(OutDrawElements, LT, AllottedGeometry, X, L.FooterCY, H.Key, H.Desc);
					X = EndX + 14.f * S;
				}
				// balance pill on the right side of the footer
				const FLinearColor BalCol = Struct->BalanceW < -0.5f ? ExoUI::ColRed : ExoUI::ColGreen;
				const FString BalTxt = FString::Printf(TEXT("%s: %s"), *EXOLOC("Баланс сети", "Grid balance"), *SignedW(Struct->BalanceW));
				DrawTextC(OutDrawElements, LT, AllottedGeometry, L.Panel.R() - 22.f * S, L.FooterCY, BalTxt, 11.5f * S, BalCol, true, 1.0f);
			}

			// ---- drag ghost + tooltip (topmost) -------------------------------------------------------------------
			if (bDragging && !DragItem.IsNone())
			{
				const FExoItemDef* IDef = ExoItems::Find(DragItem);
				const int32 ShownCount = (DragSplit && DragCount >= 2) ? FMath::Max(1, DragCount / 2) : DragCount;
				ExoUI::DrawCircle(OutDrawElements, L0 + 24, AllottedGeometry, DragPos, 24.f * S, FLinearColor(0.f, 0.f, 0.f, 0.40f));
				ExoUI::DrawItemIcon(OutDrawElements, L0 + 25, AllottedGeometry, DragPos, 42.f * S, IDef ? IDef->IconId : FName(TEXT("misc")), IDef ? IDef->Tint : FLinearColor::White, 0.95f);
				if (ShownCount > 1)
				{
					ExoUI::DrawText(OutDrawElements, L0 + 26, AllottedGeometry, FVector2D(DragPos.X + 20.f * S, DragPos.Y + 10.f * S), FString::Printf(TEXT("%d"), ShownCount), 12.f * S, ExoUI::ColText, true, 1.0f, true);
				}
			}
			else if (bMouseInside && !bDragging)
			{
				PaintTooltip(OutDrawElements, L0 + 24, AllottedGeometry);
			}

			return L0 + 30;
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
			LastMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());

			if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
			{
				// Double right-click on a HUD hotbar cell clears it (the hotbar stays visible below the panel).
				FBox2D SlotRects[ExoUI::HotbarNumSlots];
				ExoUI::HotbarSlotRects(MyGeometry.GetLocalSize(), SlotRects);
				for (int32 i = 0; i < ExoUI::HotbarNumSlots; ++i)
				{
					if (LastMousePos.X >= SlotRects[i].Min.X && LastMousePos.X < SlotRects[i].Max.X && LastMousePos.Y >= SlotRects[i].Min.Y && LastMousePos.Y < SlotRects[i].Max.Y)
					{
						U->HandleHotbarRightClick(i);
						return FocusReply();
					}
				}
				return FReply::Unhandled();
			}
			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return FReply::Unhandled();
			}
			const FCPLayout& L = Layout;
			const float S = L.S;

			if (!L.Panel.Contains(LastMousePos))
			{
				// click outside the window closes the panel (same as Esc)
				U->CloseControlPanel();
				return FReply::Handled();
			}
			if (L.CloseBtn.Contains(LastMousePos))
			{
				U->CloseControlPanel();
				return FReply::Handled();
			}

			const int32 Sel = U->GetControlPanelBlockIndex();
			const FExoBlockInstance* Block = nullptr;
			const FExoBlockDef* Def = nullptr;
			UExoConstructionSubsystem* Con = GetCon();
			if (!Con || !Con->GetBlock(U->GetControlPanelStructureId(), Sel, Block, Def) || !Block || !Def)
			{
				return FocusReply();
			}

			// ON/OFF toggle
			if (L.bHasToggle && L.ToggleBtn.Contains(LastMousePos))
			{
				if (!Block->bEnabled || Def->bFunctional)
				{
					SendReq((uint8)EExoConRequestType::ToggleBlock, U->GetControlPanelStructureId(), Sel);
				}
				return FocusReply();
			}

			// sidebar block list
			if (L.ListView.Contains(LastMousePos))
			{
				const int32 Row = SidebarRowAt(LastMousePos);
				if (Row != INDEX_NONE && FuncIndices.IsValidIndex(Row))
				{
					if (FuncIndices[Row] != Sel)
					{
						QueueScroll = 0.f;
						PickerScroll = 0.f;
						ResetDrag();
						U->SetControlPanelBlock(FuncIndices[Row]);
					}
					return FocusReply();
				}
			}

			// chips (battery mode / container filter)
			for (const FChipVis& Chip : L.Chips)
			{
				if (Chip.Rect.Contains(LastMousePos))
				{
					if (L.Device == 2)
					{
						SendReq((uint8)EExoConRequestType::SetBatteryMode, U->GetControlPanelStructureId(), Sel, Chip.Value);
					}
					else if (L.Device == 5)
					{
						SendReq((uint8)EExoConRequestType::SetFilter, U->GetControlPanelStructureId(), Sel, Chip.Value);
					}
					return FocusReply();
				}
			}

			// assembler: clear queue, row buttons, recipe picker
			if (L.Device == 4)
			{
				if (L.QueueClearBtn.Contains(LastMousePos))
				{
					if (Block->Queue.Num() > 0)
					{
						SendReq((uint8)EExoConRequestType::CancelQueue, U->GetControlPanelStructureId(), Sel, -1);
					}
					return FocusReply();
				}
				const int32 Qi = QueueRowAt(LastMousePos);
				if (Qi != INDEX_NONE && Block->Queue.IsValidIndex(Qi))
				{
					const FRect RowR = QueueRowRect(Qi);
					if (QueueBtnRect(RowR, S, 2).Contains(LastMousePos))
					{
						SendReq((uint8)EExoConRequestType::CancelQueue, U->GetControlPanelStructureId(), Sel, Qi);
						return FocusReply();
					}
					if (QueueBtnRect(RowR, S, 0).Contains(LastMousePos))
					{
						if (Qi > 0)
						{
							SendReq((uint8)EExoConRequestType::PrioritizeQueue, U->GetControlPanelStructureId(), Sel, Qi, -1);
						}
						return FocusReply();
					}
					if (QueueBtnRect(RowR, S, 1).Contains(LastMousePos))
					{
						if (Qi + 1 < Block->Queue.Num())
						{
							SendReq((uint8)EExoConRequestType::PrioritizeQueue, U->GetControlPanelStructureId(), Sel, Qi, 1);
						}
						return FocusReply();
					}
					return FocusReply();
				}
				const int32 Pi = PickerIndexAt(LastMousePos);
				if (Pi != INDEX_NONE && PickerRecipes.IsValidIndex(Pi))
				{
					const FExoMachineRecipe* R = PickerRecipes[Pi];
					// Stage 5.2: AdjustQueue on the selected block (B = block index, +1) validates the recipe against the
					// block family through ExoIndustry::RecipeAllowedForBlock, so the same click works for the regular
					// assembler (10 recipes) and the advanced assembler (16 recipes incl. the 6 rare ones).
					if (R)
					{
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI: control panel AdjustQueue request struct=%d block=%d recipe=%s delta=+1."), U->GetControlPanelStructureId(), Sel, *R->Id.ToString());
						SendReq((uint8)EExoConRequestType::AdjustQueue, U->GetControlPanelStructureId(), Sel, 1, 0, 0, 0, 0, R->Id);
					}
					return FocusReply();
				}
			}

			// inventory slots: start a drag candidate
			const int32 SlotIdx = HitSlot(LastMousePos);
			if (SlotIdx != INDEX_NONE)
			{
				SelectedSlotIdx = SlotIdx;
				const FSlotVis& V = L.Slots[SlotIdx];
				const FExoItemStack St = GetSlotStack(V);
				if (!St.IsEmpty())
				{
					DragInv = V.Inv;
					DragSlot = V.Slot;
					DragItem = St.ItemId;
					DragCount = St.Count;
					DragSplit = MouseEvent.IsControlDown();
					DragStart = LastMousePos;
					DragPos = LastMousePos;
					bDragCandidate = true;
					bDragging = false;
					return FocusReply().CaptureMouse(SharedThis(this));
				}
				return FocusReply();
			}
			return FocusReply();
		}

		virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			// The second click of a rapid right double-click arrives here in Slate: route it through the normal handler
			// (double right-click on a HUD hotbar cell clears it).
			if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
			{
				return OnMouseButtonDown(MyGeometry, MouseEvent);
			}
			return FReply::Unhandled();
		}

		virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return HasMouseCapture() ? FReply::Handled().ReleaseMouseCapture() : FReply::Unhandled();
			}
			LastMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());
			if (bDragCandidate || bDragging)
			{
				const bool bWasDragging = bDragging;
				if (bWasDragging)
				{
					HandleDrop(LastMousePos);
				}
				bDragCandidate = false;
				bDragging = false;
				DragInv = -1;
				DragSlot = -1;
				DragItem = NAME_None;
				DragCount = 0;
				DragSplit = false;
			}
			return HasMouseCapture() ? FReply::Handled().ReleaseMouseCapture() : FReply::Handled();
		}

		virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			LastMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());
			if (bDragCandidate)
			{
				if (!bDragging && FVector2D::DistSquared(LastMousePos, DragStart) > FMath::Square(6.f * Layout.S))
				{
					bDragging = true;
				}
				if (bDragging)
				{
					DragPos = LastMousePos;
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
			if (!U || !U->IsControlPanelOpen())
			{
				return FReply::Unhandled();
			}
			const FVector2D P = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			LastMousePos = P;
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());
			const FCPLayout& L = Layout;
			const float Wheel = MouseEvent.GetWheelDelta();
			if (FMath::Abs(Wheel) < 0.001f || !L.Panel.Contains(P))
			{
				return FReply::Handled();
			}
			if (L.ListView.Contains(P) && L.ListMaxScroll > 0.f)
			{
				SideScroll = FMath::Clamp(SideScroll - Wheel * L.RowStride, 0.f, L.ListMaxScroll);
				return FReply::Handled();
			}
			if (L.Device == 4)
			{
				if (L.QueueView.Contains(P) && L.QueueMaxScroll > 0.f)
				{
					QueueScroll = FMath::Clamp(QueueScroll - Wheel * L.QueueRowStride, 0.f, L.QueueMaxScroll);
					return FReply::Handled();
				}
				if (L.PickerView.Contains(P) && L.PickerMaxScroll > 0.f)
				{
					PickerScroll = FMath::Clamp(PickerScroll - Wheel * L.PickerRowStride, 0.f, L.PickerMaxScroll);
					return FReply::Handled();
				}
			}
			return FReply::Handled();
		}

		virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U)
			{
				return FReply::Unhandled();
			}
			if (InKeyEvent.GetKey() == EKeys::Escape)
			{
				// Escape priority lives in the UI subsystem: chat → control panel → inventory → pause.
				ResetDrag();
				U->OnEscape();
				return FReply::Handled();
			}
			// I / B / F and everything else: the subsystem ignores game keys while the panel is open.
			return FReply::Unhandled();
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

		UExoConstructionSubsystem* GetCon() const
		{
			UExoUISubsystem* U = UI.Get();
			UWorld* World = U ? U->GetWorld() : nullptr;
			return World ? UExoConstructionSubsystem::Get(World) : nullptr;
		}

		FReply FocusReply()
		{
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
		}

		void ResetDrag()
		{
			bDragCandidate = false;
			bDragging = false;
			DragInv = -1;
			DragSlot = -1;
			DragItem = NAME_None;
			DragCount = 0;
			DragSplit = false;
		}

		FExoItemStack GetSlotStack(const FSlotVis& V) const
		{
			if (V.Inv == 2)
			{
				const AExoPlayerController* PC = GetPC();
				const UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
				if (Inv)
				{
					const TArray<FExoItemStack>& Slots = Inv->GetSlots();
					if (Slots.IsValidIndex(V.Slot))
					{
						return Slots[V.Slot];
					}
				}
				return FExoItemStack();
			}
			if (V.Inv == 0 || V.Inv == 1)
			{
				const FExoBlockInstance* B = nullptr;
				const FExoBlockDef* D = nullptr;
				UExoUISubsystem* U = UI.Get();
				UExoConstructionSubsystem* Con = GetCon();
				if (U && Con && Con->GetBlock(U->GetControlPanelStructureId(), U->GetControlPanelBlockIndex(), B, D) && B)
				{
					const TArray<FExoItemStack>& Arr = (V.Inv == 0) ? B->InputItems : B->OutputItems;
					if (Arr.IsValidIndex(V.Slot))
					{
						return Arr[V.Slot];
					}
				}
				return FExoItemStack();
			}
			return FExoItemStack();
		}

		/**
		 * Drag & drop rule (client-side hint + request filter; the server validates authoritatively).
		 * The server MoveItem handler only accepts moves between DIFFERENT inventories and never feeds output slots,
		 * so the valid moves are: player inventory -> block input / container storage (item accepted by the block:
		 * refiner ore / assembler ingredient / container filter) and block input/output -> player inventory.
		 */
		bool IsValidDropTarget(int32 ToInv, int32 ToSlot) const
		{
			if (DragInv < 0 || DragSlot < 0 || DragItem.IsNone())
			{
				return false;
			}
			if (ToInv == DragInv)
			{
				return false;
			}
			if (ToInv == 2)
			{
				return true; // block input / output / container -> player inventory
			}
			if (ToInv == 0)
			{
				if (DragInv != 2)
				{
					return false;
				}
				const FExoBlockInstance* B = nullptr;
				const FExoBlockDef* D = nullptr;
				UExoUISubsystem* U = UI.Get();
				UExoConstructionSubsystem* Con = GetCon();
				if (!U || !Con || !Con->GetBlock(U->GetControlPanelStructureId(), U->GetControlPanelBlockIndex(), B, D) || !B || !D)
				{
					return false;
				}
				const TSharedPtr<FExoStructure> S = Con->FindStructure(U->GetControlPanelStructureId());
				if (!S.IsValid())
				{
					return false;
				}
				return D->bStoresItems && B->IsComplete() && ExoItemNetwork::BlockAcceptsItem(*S, *B, *D, DragItem);
			}
			return false; // output slots are take-only in the control panel
		}

		void SendReq(uint8 Type, int32 A, int32 B, int32 C = 0, int32 D = 0, int32 E = 0, int32 F = 0, int32 G = 0, FName Key = NAME_None)
		{
			AExoPlayerController* PC = GetPC();
			UExoConstructionSubsystem* Con = GetCon();
			if (!PC || !Con)
			{
				return;
			}
			FExoConRequest Req;
			Req.Type = Type;
			Req.A = A;
			Req.B = B;
			Req.C = C;
			Req.D = D;
			Req.E = E;
			Req.F = F;
			Req.G = G;
			Req.Key = Key;
			Con->SendRequest(PC, Req);
		}

		void HandleDrop(const FVector2D& P)
		{
			const int32 To = HitSlot(P);
			if (To == INDEX_NONE)
			{
				return;
			}
			const FSlotVis& Dst = Layout.Slots[To];
			if (Dst.Inv == DragInv && Dst.Slot == DragSlot)
			{
				return;
			}
			if (!IsValidDropTarget(Dst.Inv, Dst.Slot))
			{
				return;
			}
			UExoUISubsystem* U = UI.Get();
			if (!U)
			{
				return;
			}
			int32 Count = 0;
			if (DragSplit && DragCount >= 2)
			{
				Count = FMath::Max(1, DragCount / 2);
			}
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: MoveItem request struct=%d block=%d from=%d:%d to=%d:%d count=%d item=%s"),
				U->GetControlPanelStructureId(), U->GetControlPanelBlockIndex(), DragInv, DragSlot, Dst.Inv, Dst.Slot, Count, *DragItem.ToString());
			SendReq((uint8)EExoConRequestType::MoveItem, U->GetControlPanelStructureId(), U->GetControlPanelBlockIndex(), DragInv, DragSlot, Dst.Inv, Dst.Slot, Count, DragItem);
		}

		// ------------------------------------------------------------------------------------------------------------
		// Hit-testing helpers (valid after ComputeLayout)
		// ------------------------------------------------------------------------------------------------------------
		int32 HitSlot(const FVector2D& P) const
		{
			for (int32 i = Layout.Slots.Num() - 1; i >= 0; --i)
			{
				if (Layout.Slots[i].Rect.Contains(P))
				{
					return i;
				}
			}
			return INDEX_NONE;
		}

		int32 SidebarRowAt(const FVector2D& P) const
		{
			if (!Layout.ListView.Contains(P))
			{
				return INDEX_NONE;
			}
			const float LocalY = (float)P.Y - Layout.ListView.Y + Layout.SideScroll;
			const int32 Row = FMath::FloorToInt(LocalY / Layout.RowStride);
			if (Row < 0 || Row >= FuncIndices.Num())
			{
				return INDEX_NONE;
			}
			const float InRow = LocalY - (float)Row * Layout.RowStride;
			return InRow <= Layout.RowH ? Row : INDEX_NONE;
		}

		FRect QueueRowRect(int32 Row) const
		{
			const float S = Layout.S;
			return FRect(Layout.QueueView.X + 2.f * S, Layout.QueueView.Y + (float)Row * Layout.QueueRowStride - Layout.QueueScroll, Layout.QueueView.W - 4.f * S, Layout.QueueRowH);
		}

		int32 QueueRowAt(const FVector2D& P) const
		{
			if (Layout.Device != 4 || !Layout.QueueView.Contains(P))
			{
				return INDEX_NONE;
			}
			const float LocalY = (float)P.Y - Layout.QueueView.Y + Layout.QueueScroll;
			const int32 Row = FMath::FloorToInt(LocalY / Layout.QueueRowStride);
			const float InRow = LocalY - (float)Row * Layout.QueueRowStride;
			if (Row < 0 || InRow > Layout.QueueRowH)
			{
				return INDEX_NONE;
			}
			return Row;
		}

		int32 PickerIndexAt(const FVector2D& P) const
		{
			if (Layout.Device != 4 || !Layout.PickerView.Contains(P) || PickerRecipes.Num() == 0)
			{
				return INDEX_NONE;
			}
			const float S = Layout.S;
			const float ColW = Layout.PickerColW;
			const float CX = (float)P.X - Layout.PickerView.X;
			const int32 Col = CX < ColW + 4.f * S ? 0 : 1;
			const float InCol = Col == 0 ? CX : CX - (ColW + 8.f * S);
			if (InCol < 0.f || InCol > ColW)
			{
				return INDEX_NONE;
			}
			const float LocalY = (float)P.Y - Layout.PickerView.Y + Layout.PickerScroll;
			const int32 Row = FMath::FloorToInt(LocalY / Layout.PickerRowStride);
			const float InRow = LocalY - (float)Row * Layout.PickerRowStride;
			if (Row < 0 || InRow > Layout.PickerRowH)
			{
				return INDEX_NONE;
			}
			const int32 Idx = Row * 2 + Col;
			return Idx < PickerRecipes.Num() ? Idx : INDEX_NONE;
		}

		// ------------------------------------------------------------------------------------------------------------
		// Layout
		// ------------------------------------------------------------------------------------------------------------
		void ComputeLayout(const FVector2D& Size) const
		{
			ExoItems::EnsureInit();
			ExoBlocks::EnsureInit();
			ExoIndustry::EnsureInit();

			FCPLayout& L = Layout;
			L = FCPLayout();
			L.Size = Size;
			const float S = ExoUI::Scale(Size);
			L.S = S;
			const float Margin = 10.f * S;
			const float PW = FMath::Min(1160.f * S, FMath::Max(320.f * S, (float)Size.X - Margin * 2.f));
			const float PH = FMath::Min(660.f * S, FMath::Max(240.f * S, (float)Size.Y - Margin * 2.f));
			const float PX = ((float)Size.X - PW) * 0.5f;
			const float PY = ((float)Size.Y - PH) * 0.5f;
			L.Panel = FRect(PX, PY, PW, PH);
			L.HeaderIcon = FVector2D(PX + 32.f * S, PY + 28.f * S);
			L.CloseBtn = FRect(PX + PW - 44.f * S, PY + 13.f * S, 30.f * S, 30.f * S);
			L.FooterSepY = PY + PH - 36.f * S;
			L.FooterCY = PY + PH - 18.f * S;
			const float BodyTop = PY + 67.f * S;
			const float BodyBottom = L.FooterSepY - 10.f * S;

			// sidebar + right card
			const float SideW = 252.f * S;
			L.Sidebar = FRect(PX + 18.f * S, BodyTop, SideW, BodyBottom - BodyTop);
			L.PowerCard = FRect(L.Sidebar.X, BodyTop, SideW, 128.f * S);
			L.ListView = FRect(L.Sidebar.X, L.PowerCard.B() + 10.f * S, SideW, FMath::Max(40.f * S, L.Sidebar.B() - (L.PowerCard.B() + 10.f * S)));
			L.RightCard = FRect(L.Sidebar.R() + 14.f * S, BodyTop, (PX + PW - 18.f * S) - (L.Sidebar.R() + 14.f * S), BodyBottom - BodyTop);

			const float PadIn = 16.f * S;
			const float ContentX = L.RightCard.X + PadIn;
			const float ContentY = L.RightCard.Y + PadIn;
			const float ContentW = L.RightCard.W - PadIn * 2.f;
			const float DevTop = ContentY + 60.f * S;
			const float DevBottom = L.RightCard.B() - PadIn;
			L.BlockIcon = FVector2D(ContentX + 18.f * S, ContentY + 24.f * S);

			UExoUISubsystem* U = UI.Get();
			UExoConstructionSubsystem* Con = GetCon();
			TSharedPtr<FExoStructure> Struct = (U && Con) ? Con->FindStructure(U->GetControlPanelStructureId()) : nullptr;
			const int32 Sel = U ? U->GetControlPanelBlockIndex() : INDEX_NONE;

			// ---- functional block list ------------------------------------------------------------------------------
			FuncIndices.Reset();
			L.RowH = 46.f * S;
			L.RowStride = 50.f * S;
			if (Struct.IsValid())
			{
				for (int32 i = 0; i < Struct->Blocks.Num(); ++i)
				{
					if (IsPanelBlock(*Struct, i))
					{
						FuncIndices.Add(i);
					}
				}
			}
			L.ListMaxScroll = FMath::Max(0.f, (float)FuncIndices.Num() * L.RowStride - 4.f * S - L.ListView.H);
			SideScroll = FMath::Clamp(SideScroll, 0.f, L.ListMaxScroll);
			L.SideScroll = SideScroll;

			// ---- player inventory column geometry (always present) ---------------------------------------------------
			const float InvW = 328.f * S;
			const float GapCols = 14.f * S;
			const float DevW = FMath::Max(180.f * S, ContentW - InvW - GapCols);
			L.InvCol = FRect(ContentX + DevW + GapCols, DevTop, InvW, DevBottom - DevTop);
			L.PlayerGridPos = FVector2D(L.InvCol.X, DevTop + 24.f * S);
			const float PlayerCell = 38.f * S;
			const float PlayerGap = 3.f * S;
			L.Slots.Reset();
			for (int32 i = 0; i < UExoInventoryComponent::NumSlots; ++i)
			{
				const int32 C = i % 8;
				const int32 R = i / 8;
				FSlotVis V;
				V.Rect = FRect(L.PlayerGridPos.X + (float)C * (PlayerCell + PlayerGap), L.PlayerGridPos.Y + (float)R * (PlayerCell + PlayerGap), PlayerCell, PlayerCell);
				V.Inv = 2;
				V.Slot = i;
				L.Slots.Add(V);
			}

			PickerRecipes.Reset();
			if (!Struct.IsValid() || !Struct->Blocks.IsValidIndex(Sel))
			{
				return;
			}
			L.Selected = Sel;
			const FExoBlockInstance& Block = Struct->Blocks[Sel];
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			if (!Def)
			{
				return;
			}
			const int32 Device = DeviceKindOf(*Def);
			L.Device = Device;
			// ON/OFF toggle: functional devices (solar / battery / machines / pipes); hidden for containers.
			L.bHasToggle = Def->bFunctional && Device != 5;
			L.ToggleBtn = FRect(ContentX + ContentW - 78.f * S, ContentY + 9.f * S, 78.f * S, 30.f * S);

			const float X = ContentX;
			const float Y = DevTop;
			const float W = DevW;
			const float SlotCell = 46.f * S;
			const float SlotGap = 4.f * S;
			L.SlotCell = SlotCell;
			L.SlotGap = SlotGap;

			auto AddBlockSlots = [&](int32 InvKind, int32 NumSlots, int32 Cols, float GX, float GY)
			{
				for (int32 i = 0; i < NumSlots; ++i)
				{
					const int32 C = i % Cols;
					const int32 R = i / Cols;
					FSlotVis V;
					V.Rect = FRect(GX + (float)C * (SlotCell + SlotGap), GY + (float)R * (SlotCell + SlotGap), SlotCell, SlotCell);
					V.Inv = InvKind;
					V.Slot = i;
					L.Slots.Add(V);
				}
			};

			if (Device == 1)
			{
				// ---- Solar ----
				L.CardA = FRect(X, Y, W, 170.f * S);                    // big current output
				L.BarA = FRect(X + 18.f * S, Y + 112.f * S, W - 36.f * S, 10.f * S);
				L.CardB = FRect(X, Y + 180.f * S, W, 106.f * S);        // structure totals
				L.CardC = FRect(X, Y + 296.f * S, W, 54.f * S);         // status
			}
			else if (Device == 2)
			{
				// ---- Battery ----
				L.CardA = FRect(X, Y, W, 160.f * S);                    // charge
				L.BarA = FRect(X + 18.f * S, Y + 106.f * S, W - 36.f * S, 12.f * S);
				L.FilterRow = FRect(X, Y + 170.f * S, W, 62.f * S);     // mode chips
				L.CardC = FRect(X, Y + 242.f * S, W, 106.f * S);        // structure totals
				L.CardD = FRect(X, Y + 358.f * S, W, 52.f * S);         // status
				L.ActiveChip = (int32)Block.BatteryMode;
				{
					const TCHAR* Ru[3] = { TEXT("Авто"), TEXT("Только заряд"), TEXT("Только разряд") };
					const TCHAR* En[3] = { TEXT("Auto"), TEXT("Charge only"), TEXT("Discharge only") };
					float CX = X;
					for (int32 i = 0; i < 3; ++i)
					{
						const FString Lbl = ExoLoc::Tr(Ru[i], En[i]);
						const float CW = (float)ExoUI::MeasureText(Lbl, 11.f * S, true).X + 24.f * S;
						FChipVis Chip;
						Chip.Rect = FRect(CX, L.FilterRow.Y + 22.f * S, CW, 28.f * S);
						Chip.Label = Lbl;
						Chip.Value = i;
						L.Chips.Add(Chip);
						CX += CW + 6.f * S;
					}
				}
			}
			else if (Device == 3 || Device == 4)
			{
				// ---- Refiner / Assembler ----
				const bool bAsm = Device == 4;
				L.CardA = FRect(X, Y, W, bAsm ? 76.f * S : 84.f * S);   // current recipe + progress
				L.BarA = FRect(X + 16.f * S, Y + (bAsm ? 34.f * S : 40.f * S), W - 32.f * S, 8.f * S);
				float GY = Y + L.CardA.H + 12.f * S;
				if (bAsm)
				{
					// queue
					const float ClearW = 136.f * S;
					L.QueueClearBtn = FRect(X + W - ClearW, GY, ClearW, 24.f * S);
					L.QueueView = FRect(X, GY + 26.f * S, W, 86.f * S);
					L.QueueRowH = 26.f * S;
					L.QueueRowStride = 30.f * S;
					L.QueueMaxScroll = FMath::Max(0.f, (float)Block.Queue.Num() * L.QueueRowStride - 4.f * S - L.QueueView.H);
					QueueScroll = FMath::Clamp(QueueScroll, 0.f, L.QueueMaxScroll);
					L.QueueScroll = QueueScroll;

					// recipe picker
					const float PickerTop = L.QueueView.B() + 8.f * S;
					L.PickerView = FRect(X, PickerTop + 16.f * S, W, 104.f * S);
					L.PickerRowH = 32.f * S;
					L.PickerRowStride = 36.f * S;
					L.PickerCols = 2;
					L.PickerColW = (W - 8.f * S) * 0.5f;
					// Stage 5.2: the recipe list comes from the registry per block definition — regular assembler: 10 regular
					// recipes; advanced assembler: all 16 assembler recipes (10 regular + 6 rare).
					PickerRecipes = ExoIndustry::RecipesForBlock(*Def);
					const int32 Rows = FMath::DivideAndRoundUp(PickerRecipes.Num(), 2);
					L.PickerMaxScroll = FMath::Max(0.f, (float)Rows * L.PickerRowStride - 4.f * S - L.PickerView.H);
					PickerScroll = FMath::Clamp(PickerScroll, 0.f, L.PickerMaxScroll);
					L.PickerScroll = PickerScroll;

					GY = L.PickerView.B() + 10.f * S;
				}
				else
				{
					GY += 14.f * S; // extra breathing room for the refiner grid row
				}

				// input / output inventories
				const int32 InN = FMath::Max(0, Def->InputSlots);
				const int32 OutN = FMath::Max(0, Def->OutputSlots);
				const int32 InCols = InN <= 1 ? 1 : (InN <= 4 ? 2 : (InN <= 6 ? 3 : 4));
				const int32 InRows = FMath::Max(1, FMath::DivideAndRoundUp(InN, InCols));
				const int32 OutCols = OutN <= 2 ? 1 : 2;
				const int32 OutRows = FMath::Max(1, FMath::DivideAndRoundUp(FMath::Max(OutN, 1), OutCols));
				const float GridTop = GY + 18.f * S;
				const float InW = InN > 0 ? (float)InCols * SlotCell + (float)(InCols - 1) * SlotGap : 0.f;
				const float InH = InN > 0 ? (float)InRows * SlotCell + (float)(InRows - 1) * SlotGap : 0.f;
				L.InputGridPos = FVector2D(X, GridTop);
				L.InputCols = InCols;
				L.OutputCols = OutCols;
				AddBlockSlots(0, InN, InCols, X, GridTop);
				const float OutX = X + InW + (InN > 0 ? 18.f * S : 0.f);
				const float OutW = OutN > 0 ? (float)OutCols * SlotCell + (float)(OutCols - 1) * SlotGap : 0.f;
				const float OutH = OutN > 0 ? (float)OutRows * SlotCell + (float)(OutRows - 1) * SlotGap : 0.f;
				L.OutputGridPos = FVector2D(OutX, GridTop);
				AddBlockSlots(1, OutN, OutCols, OutX, GridTop);
				L.InfoTextPos = FVector2D(OutX + OutW + 16.f * S, GridTop + 4.f * S);
				L.InfoTextW = FMath::Max(40.f * S, X + W - L.InfoTextPos.X);
				const float GridH = FMath::Max(InH, OutH);
				const float NextY = GridTop + GridH + 14.f * S;
				if (!bAsm)
				{
					L.CardD = FRect(X, NextY, W, 112.f * S);
				}
				else
				{
					L.StorageView = FRect(X, NextY, W, FMath::Max(10.f * S, DevBottom - NextY)); // info strip (hint)
				}
			}
			else if (Device == 5)
			{
				// ---- Container ----
				L.FilterRow = FRect(X, Y, W, 52.f * S);
				L.ActiveChip = (int32)Block.Filter;
				{
					float CX = X;
					for (int32 i = 0; i < 6; ++i)
					{
						const FString Lbl = FilterLabel((EExoItemFilter)i);
						const float CW = (float)ExoUI::MeasureText(Lbl, 11.f * S, true).X + 18.f * S;
						FChipVis Chip;
						Chip.Rect = FRect(CX, L.FilterRow.Y + 20.f * S, CW, 26.f * S);
						Chip.Label = Lbl;
						Chip.Value = i;
						L.Chips.Add(Chip);
						CX += CW + 4.f * S;
					}
				}
				L.CardA = FRect(X, Y + 56.f * S, W, 44.f * S);
				L.BarA = FRect(X + 16.f * S, Y + 56.f * S + 24.f * S, W - 32.f * S, 6.f * S);
				L.StorageView = FRect(X, Y + 112.f * S, W, 260.f * S);
				const int32 N = FMath::Clamp(Def->InputSlots, 0, 64);
				const int32 Cols = N > 16 ? 6 : (N > 8 ? 5 : 4);
				L.InputGridPos = FVector2D(X, L.StorageView.Y + 18.f * S);
				L.InputCols = Cols;
				AddBlockSlots(0, N, Cols, X, L.StorageView.Y + 18.f * S);
			}
			else if (Device == 6)
			{
				// ---- Conveyor / pipe ----
				L.CardA = FRect(X, Y, W, 232.f * S);
				L.CardB = FRect(X, Y + 242.f * S, W, 150.f * S);
			}
			else
			{
				// ---- Generic functional block ----
				L.CardA = FRect(X, Y, W, 150.f * S);
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Paint helpers
		// ------------------------------------------------------------------------------------------------------------
		void DrawBar(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, const FRect& R, float Frac, const FLinearColor& FillCol) const
		{
			const float Rad = R.H * 0.5f;
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), Rad, FLinearColor(0.03f, 0.035f, 0.045f, 0.85f), WithA(ExoUI::ColBorder, 0.9f), 1.f * S);
			const float Inner = R.W - 2.f * S;
			const float FW = FMath::Clamp(Frac, 0.f, 1.f) * Inner;
			if (FW > 0.5f)
			{
				ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(R.X + 1.f * S, R.Y + 1.f * S), FVector2D(FMath::Max(FW, R.H - 2.f * S), R.H - 2.f * S), FMath::Max(1.f, Rad - 1.f * S), FillCol);
			}
		}

		void DrawCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, const FRect& R, const FLinearColor& Fill = FLinearColor(0.080f, 0.088f, 0.104f, 0.82f)) const
		{
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), 10.f * S, Fill, ExoUI::ColBorder, 1.f * S);
		}

		void DrawInfoRow(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float LeftX, float RightX, float CY, const FString& Label, const FString& Value, const FLinearColor& ValueCol, bool bValueBold = true) const
		{
			DrawTextC(Out, Layer, Geo, LeftX, CY, Label, 12.f * S, ExoUI::ColTextDim, false);
			DrawTextC(Out, Layer + 1, Geo, RightX, CY, Value, 12.5f * S, ValueCol, bValueBold, 1.0f);
		}

		void PaintPowerCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FCPLayout& L = Layout;
			const float Sc = L.S;
			const FRect& R = L.PowerCard;
			DrawCard(Out, Layer, Geo, Sc, R, FLinearColor(0.074f, 0.082f, 0.098f, 0.88f));
			const float InX = R.X + 16.f * Sc;
			const float InR = R.R() - 16.f * Sc;
			ExoUI::DrawText(Out, Layer + 1, Geo, FVector2D(InX, R.Y + 12.f * Sc), EXOLOC("ЭНЕРГОСИСТЕМА", "POWER GRID"), 10.f * Sc, ExoUI::ColTextFaint, true);

			DrawInfoRow(Out, Layer + 1, Geo, Sc, InX, InR, R.Y + 38.f * Sc, EXOLOC("Генерация", "Generation"), FmtW(S.TotalGenW), ExoUI::ColGreen);
			DrawInfoRow(Out, Layer + 1, Geo, Sc, InX, InR, R.Y + 56.f * Sc, EXOLOC("Потребление", "Consumption"), FmtW(S.TotalUseW), ExoUI::ColText);

			// batteries: stored / capacity + percent bar
			DrawInfoRow(Out, Layer + 1, Geo, Sc, InX, InR, R.Y + 75.f * Sc, EXOLOC("Батареи", "Batteries"), FString::Printf(TEXT("%s / %s"), *FmtWh(S.StoredWh), *FmtWh(S.CapacityWh)), ExoUI::ColText);
			const float BattFrac = S.CapacityWh > 0.01f ? FMath::Clamp(S.StoredWh / S.CapacityWh, 0.f, 1.f) : 0.f;
			DrawBar(Out, Layer + 1, Geo, Sc, FRect(InX, R.Y + 89.f * Sc, InR - InX, 6.f * Sc), BattFrac, ExoUI::ColAccent);

			const FLinearColor BalCol = S.BalanceW < -0.5f ? ExoUI::ColRed : ExoUI::ColGreen;
			DrawInfoRow(Out, Layer + 1, Geo, Sc, InX, InR, R.Y + 110.f * Sc, EXOLOC("Баланс", "Balance"), SignedW(S.BalanceW), BalCol);
		}

		void PaintSidebarList(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FCPLayout& L = Layout;
			const float Sc = L.S;
			const FRect& V = L.ListView;
			const UExoUISubsystem* U = UI.Get();
			const int32 Selected = U ? U->GetControlPanelBlockIndex() : INDEX_NONE;

			if (FuncIndices.Num() == 0)
			{
				DrawTextC(Out, Layer + 1, Geo, V.X + V.W * 0.5f, V.Y + 40.f * Sc, EXOLOC("Нет функциональных блоков", "No functional blocks"), 12.f * Sc, ExoUI::ColTextDim, false, 0.5f);
				return;
			}

			Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));
			const bool bListHover = bMouseInside && V.Contains(LastMousePos);
			for (int32 Row = 0; Row < FuncIndices.Num(); ++Row)
			{
				const float RY = V.Y + (float)Row * L.RowStride - L.SideScroll;
				if (RY + L.RowH < V.Y - 1.f * Sc || RY > V.B() + 1.f * Sc)
				{
					continue;
				}
				const int32 BlockIdx = FuncIndices[Row];
				if (!S.Blocks.IsValidIndex(BlockIdx))
				{
					continue;
				}
				const FExoBlockInstance& B = S.Blocks[BlockIdx];
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (!Def)
				{
					continue;
				}
				const FRect RowR(V.X, RY, V.W, L.RowH);
				const bool bSel = (BlockIdx == Selected);
				const bool bHover = bListHover && RowR.Contains(LastMousePos);

				const FLinearColor Fill = bSel ? FLinearColor(0.165f, 0.115f, 0.075f, 0.95f)
					: (bHover ? FLinearColor(0.115f, 0.125f, 0.145f, 0.90f) : FLinearColor(0.080f, 0.087f, 0.102f, 0.80f));
				ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 10.f * Sc, Fill,
					bSel ? ExoUI::ColAccent : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder), bSel ? 1.6f * Sc : 1.f * Sc);
				if (bSel)
				{
					ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(RowR.X + 0.5f * Sc, RowR.Y + 9.f * Sc), FVector2D(3.f * Sc, RowR.H - 18.f * Sc), 1.5f * Sc, ExoUI::ColAccent);
				}

				const float CY = RowR.Y + RowR.H * 0.5f;
				ExoUI::DrawItemIcon(Out, Layer + 3, Geo, FVector2D(RowR.X + 24.f * Sc, CY), 28.f * Sc, Def->IconId, Def->Tint, 1.f);
				const FStateInfo St = StateOfBlock(S, BlockIdx);
				const float TextX = RowR.X + 46.f * Sc;
				const float RightEdge = RowR.R() - 10.f * Sc;
				const FString PwrTxt = St.Power;
				const float PwrW = PwrTxt.IsEmpty() ? 0.f : (float)ExoUI::MeasureText(PwrTxt, 10.5f * Sc, true).X;
				const float NameMaxW = FMath::Max(20.f * Sc, RightEdge - PwrW - 8.f * Sc - TextX);
				ExoUI::DrawText(Out, Layer + 3, Geo, FVector2D(TextX, RowR.Y + 7.f * Sc), ExoUI::Ellipsize(ExoBlocks::DisplayName(Def->Id), 12.5f * Sc, bSel, NameMaxW), 12.5f * Sc, bSel ? ExoUI::ColText : FLinearColor(0.92f, 0.93f, 0.95f, 1.f), bSel);
				// second line: state dot + state label
				const float Line2CY = RowR.Y + 30.f * Sc;
				ExoUI::DrawCircle(Out, Layer + 3, Geo, FVector2D(TextX + 3.5f * Sc, Line2CY), 3.2f * Sc, St.Color);
				DrawTextC(Out, Layer + 3, Geo, TextX + 12.f * Sc, Line2CY, ExoUI::Ellipsize(St.Label, 10.5f * Sc, false, NameMaxW - 12.f * Sc), 10.5f * Sc, St.Color, false);
				if (!PwrTxt.IsEmpty())
				{
					DrawTextC(Out, Layer + 3, Geo, RightEdge, CY, PwrTxt, 10.5f * Sc, ExoUI::ColTextDim, true, 1.0f);
				}
			}
			Out.PopClip();

			// thin scroll indicator
			if (L.ListMaxScroll > 0.5f)
			{
				const float TrackX = V.R() - 3.f * Sc;
				const float TrackH = V.H;
				const float ContentH = V.H + L.ListMaxScroll;
				const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 24.f * Sc, V.H);
				const float ThumbY = V.Y + (V.H - ThumbH) * (L.SideScroll / FMath::Max(L.ListMaxScroll, 1.f));
				ExoUI::DrawRounded(Out, Layer + 4, Geo, FVector2D(TrackX, V.Y), FVector2D(2.5f * Sc, TrackH), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.06f));
				ExoUI::DrawRounded(Out, Layer + 5, Geo, FVector2D(TrackX, ThumbY), FVector2D(2.5f * Sc, ThumbH), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.24f));
			}
		}

		void PaintTotalsCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, const FExoStructure& St, const FRect& R) const
		{
			DrawCard(Out, Layer, Geo, S, R);
			const float InX = R.X + 16.f * S;
			const float InR = R.R() - 16.f * S;
			ExoUI::DrawText(Out, Layer + 1, Geo, FVector2D(InX, R.Y + 10.f * S), EXOLOC("ЭНЕРГОСИСТЕМА ПОСТРОЙКИ", "STRUCTURE POWER"), 10.f * S, ExoUI::ColTextFaint, true);
			DrawInfoRow(Out, Layer + 1, Geo, S, InX, InR, R.Y + 38.f * S, EXOLOC("Генерация", "Generation"), FmtW(St.TotalGenW), ExoUI::ColGreen);
			DrawInfoRow(Out, Layer + 1, Geo, S, InX, InR, R.Y + 60.f * S, EXOLOC("Потребление", "Consumption"), FmtW(St.TotalUseW), ExoUI::ColText);
			const FLinearColor BalCol = St.BalanceW < -0.5f ? ExoUI::ColRed : ExoUI::ColGreen;
			DrawInfoRow(Out, Layer + 1, Geo, S, InX, InR, R.Y + 82.f * S, EXOLOC("Баланс", "Balance"), SignedW(St.BalanceW), BalCol);
		}

		void PaintStatusCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, const FRect& R, const FStateInfo& St, const FString& Label /*left caption*/) const
		{
			DrawCard(Out, Layer, Geo, S, R);
			const float CY = R.Y + R.H * 0.5f;
			DrawTextC(Out, Layer + 1, Geo, R.X + 16.f * S, CY, Label, 12.f * S, ExoUI::ColTextDim, false);
			const float TxtW = (float)ExoUI::MeasureText(St.Label, 13.f * S, true).X;
			DrawTextC(Out, Layer + 1, Geo, R.R() - 16.f * S, CY, St.Label, 13.f * S, St.Color, true, 1.0f);
			ExoUI::DrawCircle(Out, Layer + 1, Geo, FVector2D(R.R() - 16.f * S - TxtW - 11.f * S, CY), 3.8f * S, St.Color);
		}

		void PaintChips(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo) const
		{
			const FCPLayout& L = Layout;
			const float S = L.S;
			for (const FChipVis& C : L.Chips)
			{
				const bool bActive = C.Value == L.ActiveChip;
				const bool bHover = bMouseInside && C.Rect.Contains(LastMousePos);
				const float Rad = C.Rect.H * 0.5f;
				ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(C.Rect.X, C.Rect.Y), FVector2D(C.Rect.W, C.Rect.H), Rad,
					bActive ? ExoUI::ColAccent : (bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot),
					bActive ? ExoUI::ColAccent : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder), 1.2f * S);
				DrawTextC(Out, Layer + 1, Geo, C.Rect.X + C.Rect.W * 0.5f, C.Rect.Y + C.Rect.H * 0.5f, C.Label, 11.f * S,
					bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : ExoUI::ColText, bActive, 0.5f);
			}
		}

		/** Progress card shared by refiner & assembler (current recipe, state, power, bar, %, remaining time). */
		void PaintMachineProgress(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, const FRect& R, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FStateInfo& St) const
		{
			const FCPLayout& L = Layout;
			DrawCard(Out, Layer, Geo, S, R);
			const FExoMachineRecipe* Recipe = Block.CurrentRecipe.IsNone() ? nullptr : ExoIndustry::FindRecipe(Block.CurrentRecipe);
			const float InX = R.X + 16.f * S;
			const float InR = R.R() - 16.f * S;
			const bool bHasRecipe = Recipe != nullptr;
			FString Title;
			if (bHasRecipe)
			{
				Title = ExoIndustry::RecipeName(*Recipe);
			}
			else
			{
				Title = Block.bEnabled ? EXOLOC("Нет активного рецепта", "No active recipe") : EXOLOC("Выключено", "Off");
			}
			DrawTextC(Out, Layer + 1, Geo, InX, R.Y + 19.f * S, ExoUI::Ellipsize(Title, 13.5f * S, true, R.W - 32.f * S - 150.f * S), 13.5f * S, bHasRecipe ? ExoUI::ColText : ExoUI::ColTextDim, bHasRecipe);
			const float PowerW = Block.MachineState == EExoMachineState::Working
				? (Block.InPowerW > 0.05f ? Block.InPowerW : (Block.RequestedPowerW > 0.f ? Block.RequestedPowerW : (Recipe ? Recipe->PowerW : Def.PowerUseW)))
				: 0.f;
			const FString PowerTxt = FString::Printf(TEXT("%s: %s"), *EXOLOC("Потребление", "Consumption"), *FmtW(PowerW));
			DrawTextC(Out, Layer + 1, Geo, InR, R.Y + 19.f * S, PowerTxt, 12.f * S, Block.MachineState == EExoMachineState::Working ? ExoUI::ColTextDim : ExoUI::ColTextFaint, false, 1.0f);

			const float Total = Block.ProgressTotal > 0.001f ? Block.ProgressTotal : (Recipe ? Recipe->TimeSeconds : 0.f);
			const float Frac = Total > 0.001f ? FMath::Clamp(Block.ProgressSeconds / Total, 0.f, 1.f) : 0.f;
			const FLinearColor BarCol = Block.MachineState == EExoMachineState::Working ? ExoUI::ColAccent
				: (Block.MachineState == EExoMachineState::NoPower ? ExoUI::ColRed : FLinearColor(0.55f, 0.42f, 0.26f, 1.f));
			DrawBar(Out, Layer + 1, Geo, S, L.BarA, Frac, BarCol);
			const float LineY = L.BarA.B() + 13.f * S;
			DrawTextC(Out, Layer + 1, Geo, InX, LineY, FString::Printf(TEXT("%d %%"), FMath::RoundToInt(Frac * 100.f)), 12.5f * S, ExoUI::ColText, true);
			FString RemTxt;
			if (bHasRecipe && Total > 0.001f)
			{
				const float Rem = FMath::Max(0.f, Total - Block.ProgressSeconds);
				RemTxt = FString::Printf(TEXT("%s: %s %s"), *EXOLOC("Осталось", "Remaining"), *FmtNum(Rem, 1), *EXOLOC("с", "s"));
			}
			else
			{
				RemTxt = FString::Printf(TEXT("%s: %s"), *EXOLOC("Состояние", "State"), *St.Label);
			}
			DrawTextC(Out, Layer + 1, Geo, InR, LineY, RemTxt, 11.5f * S, ExoUI::ColTextDim, false, 1.0f);
		}

		void PaintDevice(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, const FExoStructure& Struct, int32 BlockIdx, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FStateInfo& St) const
		{
			const FCPLayout& L = Layout;
			const float S = L.S;
			const float InX = L.CardA.X + 16.f * S;
			const float InR = L.CardA.R() - 16.f * S;

			switch (L.Device)
			{
			case 1: // ---------------------------------------------------------------- Solar
			{
				DrawCard(Out, Base, Geo, S, L.CardA);
				const float Peak = FMath::Max(0.f, Def.PowerPeakW);
				const float OutW = FMath::Max(0.f, Block.OutPowerW);
				const float Frac = Peak > 0.01f ? FMath::Clamp(OutW / Peak, 0.f, 1.f) : 0.f;
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(InX, L.CardA.Y + 16.f * S), EXOLOC("ВЫРАБОТКА", "OUTPUT"), 10.5f * S, ExoUI::ColTextFaint, true);
				const FLinearColor ValCol = (Block.bEnabled && OutW > 0.5f) ? ExoUI::ColAccentHi : ExoUI::ColTextFaint;
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(InX, L.CardA.Y + 34.f * S), FmtW(OutW), 34.f * S, ValCol, true);
				DrawTextC(Out, Base + 1, Geo, InR, L.CardA.Y + 68.f * S, FString::Printf(TEXT("%s: %s"), *EXOLOC("Максимум", "Maximum"), *FmtW(Peak)), 12.f * S, ExoUI::ColTextDim, false, 1.0f);
				DrawBar(Out, Base + 1, Geo, S, L.BarA, Block.bEnabled ? Frac : 0.f, ExoUI::ColAccent);
				DrawTextC(Out, Base + 1, Geo, InX, L.BarA.B() + 13.f * S, FString::Printf(TEXT("%d %% %s"), FMath::RoundToInt((Block.bEnabled ? Frac : 0.f) * 100.f), *EXOLOC("от пиковой мощности", "of peak power")), 11.f * S, ExoUI::ColTextDim, false);
				DrawTextC(Out, Base + 1, Geo, InR, L.BarA.B() + 13.f * S, FmtW(Peak), 11.f * S, ExoUI::ColTextFaint, false, 1.0f);

				PaintTotalsCard(Out, Base, Geo, S, Struct, L.CardB);
				PaintStatusCard(Out, Base, Geo, S, L.CardC, St, EXOLOC("Состояние", "State"));
				break;
			}
			case 2: // ---------------------------------------------------------------- Battery
			{
				DrawCard(Out, Base, Geo, S, L.CardA);
				const float Cap = FMath::Max(0.f, Def.PowerCapWh);
				const float Charge = FMath::Clamp(Block.ChargeWh, 0.f, Cap > 0.f ? Cap : Block.ChargeWh);
				const float Frac = Cap > 0.01f ? FMath::Clamp(Charge / Cap, 0.f, 1.f) : 0.f;
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(InX, L.CardA.Y + 16.f * S), EXOLOC("ЗАРЯД", "CHARGE"), 10.5f * S, ExoUI::ColTextFaint, true);
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(InX, L.CardA.Y + 32.f * S), FString::Printf(TEXT("%s %%"), *FmtNum(Frac * 100.f, 1)), 34.f * S, ExoUI::ColAccentHi, true);
				DrawTextC(Out, Base + 1, Geo, InR, L.CardA.Y + 62.f * S, FString::Printf(TEXT("%s / %s"), *FmtWh(Charge), *FmtWh(Cap)), 14.f * S, ExoUI::ColText, true, 1.0f);
				DrawTextC(Out, Base + 1, Geo, InR, L.CardA.Y + 82.f * S, FString::Printf(TEXT("%s: %s"), *EXOLOC("Ёмкость", "Capacity"), *FmtWh(Cap)), 11.f * S, ExoUI::ColTextDim, false, 1.0f);
				const FLinearColor BarCol = Block.ChargeW > 0.5f ? ExoUI::ColGreen : (Block.DischargeW > 0.5f ? ExoUI::ColStatOrange : ExoUI::ColAccent);
				DrawBar(Out, Base + 1, Geo, S, L.BarA, Frac, BarCol);
				const float RowY = L.BarA.B() + 18.f * S;
				ExoUI::DrawCircle(Out, Base + 1, Geo, FVector2D(InX + 4.f * S, RowY), 3.6f * S, ExoUI::ColGreen);
				DrawTextC(Out, Base + 1, Geo, InX + 14.f * S, RowY, FString::Printf(TEXT("%s: %s"), *EXOLOC("Заряд", "Charging"), *FmtW(Block.ChargeW)), 12.5f * S, Block.ChargeW > 0.5f ? ExoUI::ColGreen : ExoUI::ColTextDim, Block.ChargeW > 0.5f);
				ExoUI::DrawCircle(Out, Base + 1, Geo, FVector2D(InR - 110.f * S, RowY), 3.6f * S, ExoUI::ColStatOrange);
				DrawTextC(Out, Base + 1, Geo, InR, RowY, FString::Printf(TEXT("%s: %s"), *EXOLOC("Разряд", "Discharging"), *FmtW(Block.DischargeW)), 12.5f * S, Block.DischargeW > 0.5f ? ExoUI::ColStatOrange : ExoUI::ColTextDim, Block.DischargeW > 0.5f, 1.0f);

				// mode chips
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(L.FilterRow.X, L.FilterRow.Y + 2.f * S), EXOLOC("РЕЖИМ РАБОТЫ", "OPERATING MODE"), 10.f * S, ExoUI::ColTextFaint, true);
				PaintChips(Out, Base + 2, Geo);

				PaintTotalsCard(Out, Base, Geo, S, Struct, L.CardC);
				PaintStatusCard(Out, Base, Geo, S, L.CardD, St, EXOLOC("Состояние", "State"));
				break;
			}
			case 3: // ---------------------------------------------------------------- Refiner
			case 4: // ---------------------------------------------------------------- Assembler
			{
				const bool bAsm = L.Device == 4;
				PaintMachineProgress(Out, Base, Geo, S, L.CardA, Block, Def, St);

				if (bAsm)
				{
					// ---- production queue ----
					const float LabelY = L.QueueClearBtn.Center().Y;
					DrawTextC(Out, Base + 1, Geo, L.QueueClearBtn.X - 2.f * S, LabelY, EXOLOC("ОЧЕРЕДЬ ПРОИЗВОДСТВА", "PRODUCTION QUEUE"), 10.f * S, ExoUI::ColTextFaint, true, 1.0f);
					{
						const bool bHasQueue = Block.Queue.Num() > 0;
						const bool bHover = bMouseInside && L.QueueClearBtn.Contains(LastMousePos) && bHasQueue;
						ExoUI::DrawRounded(Out, Base + 1, Geo, FVector2D(L.QueueClearBtn.X, L.QueueClearBtn.Y), FVector2D(L.QueueClearBtn.W, L.QueueClearBtn.H), 7.f * S,
							bHover ? FLinearColor(0.93f, 0.27f, 0.27f, 0.22f) : ExoUI::ColSlot, bHover ? ExoUI::ColRed : ExoUI::ColBorder, 1.f * S);
						DrawTextC(Out, Base + 2, Geo, L.QueueClearBtn.X + L.QueueClearBtn.W * 0.5f, L.QueueClearBtn.Center().Y, EXOLOC("Очистить очередь", "Clear queue"), 10.5f * S, bHasQueue ? (bHover ? FLinearColor(1.f, 0.72f, 0.66f, 1.f) : ExoUI::ColText) : ExoUI::ColTextFaint, false, 0.5f);
					}

					// queue view
					ExoUI::DrawRounded(Out, Base + 1, Geo, FVector2D(L.QueueView.X, L.QueueView.Y), FVector2D(L.QueueView.W, L.QueueView.H), 8.f * S, FLinearColor(0.052f, 0.058f, 0.070f, 0.72f), ExoUI::ColBorder, 1.f * S);
					Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(L.QueueView.W, L.QueueView.H), FSlateLayoutTransform(FVector2D(L.QueueView.X, L.QueueView.Y)))));
					if (Block.Queue.Num() == 0)
					{
						DrawTextC(Out, Base + 2, Geo, L.QueueView.Center().X, L.QueueView.Center().Y, EXOLOC("Очередь пуста — выберите рецепт ниже", "Queue is empty — pick a recipe below"), 11.5f * S, ExoUI::ColTextFaint, false, 0.5f);
					}
					const float Total = Block.ProgressTotal > 0.001f ? Block.ProgressTotal : 0.f;
					const float Frac = Total > 0.001f ? FMath::Clamp(Block.ProgressSeconds / Total, 0.f, 1.f) : 0.f;
					for (int32 Qi = 0; Qi < Block.Queue.Num(); ++Qi)
					{
						const FRect RowR = QueueRowRect(Qi);
						if (RowR.B() < L.QueueView.Y - 1.f * S || RowR.Y > L.QueueView.B() + 1.f * S)
						{
							continue;
						}
						const FExoQueueItem& Q = Block.Queue[Qi];
						const bool bFront = (Qi == 0);
						const float RowCY = RowR.Y + RowR.H * 0.5f;
						ExoUI::DrawRounded(Out, Base + 2, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 6.f * S,
							bFront ? FLinearColor(0.16f, 0.11f, 0.075f, 0.92f) : FLinearColor(0.095f, 0.103f, 0.120f, 0.90f),
							bFront ? ExoUI::ColAccentLine : ExoUI::ColBorder, 1.f * S);
						DrawTextC(Out, Base + 3, Geo, RowR.X + 11.f * S, RowCY, FString::Printf(TEXT("%d"), Qi + 1), 10.5f * S, ExoUI::ColTextFaint, true);
						const FExoMachineRecipe* Recipe = ExoIndustry::FindRecipe(Q.RecipeId);
						const FString RName = Recipe ? ExoIndustry::RecipeName(*Recipe) : Q.RecipeId.ToString();
						const FString Line = FString::Printf(TEXT("%s  ×%d"), *RName, Q.Count);
						const float TxtMaxW = RowR.W - 26.f * S - 84.f * S;
						DrawTextC(Out, Base + 3, Geo, RowR.X + 26.f * S, RowCY - (bFront ? 0.5f * S : 0.f), ExoUI::Ellipsize(Line, 12.f * S, bFront, TxtMaxW), 12.f * S, bFront ? ExoUI::ColText : FLinearColor(0.88f, 0.89f, 0.92f, 1.f), bFront);
						if (bFront && Block.CurrentRecipe == Q.RecipeId)
						{
							// thin progress bar along the bottom of the front row
							const FRect Mini(RowR.X + 26.f * S, RowR.B() - 3.5f * S, FMath::Max(10.f * S, TxtMaxW), 2.f * S);
							ExoUI::DrawRounded(Out, Base + 3, Geo, FVector2D(Mini.X, Mini.Y), FVector2D(Mini.W, Mini.H), 1.f * S, FLinearColor(1.f, 1.f, 1.f, 0.10f));
							if (Frac > 0.005f)
							{
								ExoUI::DrawRounded(Out, Base + 4, Geo, FVector2D(Mini.X, Mini.Y), FVector2D(FMath::Max(Mini.H, Mini.W * Frac), Mini.H), 1.f * S, ExoUI::ColAccent);
							}
						}
						// ▲ ▼ ✕ buttons
						for (int32 Bi = 0; Bi < 3; ++Bi)
						{
							const FRect BR = QueueBtnRect(RowR, S, Bi);
							const bool bEnabled = (Bi == 0) ? (Qi > 0) : ((Bi == 1) ? (Qi + 1 < Block.Queue.Num()) : true);
							const bool bHov = bEnabled && bMouseInside && L.QueueView.Contains(LastMousePos) && BR.Contains(LastMousePos);
							ExoUI::DrawRounded(Out, Base + 3, Geo, FVector2D(BR.X, BR.Y), FVector2D(BR.W, BR.H), 5.f * S,
								bHov ? ExoUI::ColSlotHi : FLinearColor(1.f, 1.f, 1.f, 0.04f), bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * S);
							const FLinearColor ICol = !bEnabled ? ExoUI::ColTextFaint : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
							const FVector2D C = BR.Center();
							if (Bi == 0 || Bi == 1)
							{
								const float Sz = 4.2f * S;
								const float YBase = (Bi == 0) ? C.Y + Sz * 0.5f : C.Y - Sz * 0.5f;
								const float YTip = (Bi == 0) ? C.Y - Sz * 0.5f : C.Y + Sz * 0.5f;
								for (int32 k = 0; k < 4; ++k)
								{
									const float T = ((float)k + 0.5f) / 4.f;
									const float HW = Sz * (1.f - T) * 0.95f;
									const float YY = FMath::Lerp(YBase, YTip, T);
									ExoUI::DrawLine(Out, Base + 4, Geo, FVector2D(C.X - HW, YY), FVector2D(C.X + HW, YY), ICol, 1.6f * S);
								}
							}
							else
							{
								const float Sz = 4.2f * S;
								ExoUI::DrawLine(Out, Base + 4, Geo, FVector2D(C.X - Sz, C.Y - Sz), FVector2D(C.X + Sz, C.Y + Sz), ICol, 1.6f * S);
								ExoUI::DrawLine(Out, Base + 4, Geo, FVector2D(C.X + Sz, C.Y - Sz), FVector2D(C.X - Sz, C.Y + Sz), ICol, 1.6f * S);
							}
						}
					}
					Out.PopClip();

					// ---- recipe picker (RecipesForBlock: regular 10 · advanced 16 incl. the 6 rare recipes) ----
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(L.PickerView.X, L.PickerView.Y - 16.f * S), FString::Printf(TEXT("%s · %d"), *EXOLOC("РЕЦЕПТЫ", "RECIPES"), PickerRecipes.Num()), 10.f * S, ExoUI::ColTextFaint, true);
					ExoUI::DrawRounded(Out, Base + 1, Geo, FVector2D(L.PickerView.X, L.PickerView.Y), FVector2D(L.PickerView.W, L.PickerView.H), 8.f * S, FLinearColor(0.052f, 0.058f, 0.070f, 0.72f), ExoUI::ColBorder, 1.f * S);
					Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(L.PickerView.W, L.PickerView.H), FSlateLayoutTransform(FVector2D(L.PickerView.X, L.PickerView.Y)))));
					if (PickerRecipes.Num() == 0)
					{
						DrawTextC(Out, Base + 2, Geo, L.PickerView.Center().X, L.PickerView.Center().Y, EXOLOC("Нет рецептов сборщика", "No assembler recipes"), 11.5f * S, ExoUI::ColTextFaint, false, 0.5f);
					}
					TArray<FExoCraftIngredient> Ings;
					for (int32 Pi = 0; Pi < PickerRecipes.Num(); ++Pi)
					{
						const int32 Row = Pi / 2;
						const int32 Col = Pi % 2;
						const FRect RowR(L.PickerView.X + (float)Col * (L.PickerColW + 8.f * S), L.PickerView.Y + (float)Row * L.PickerRowStride - L.PickerScroll, L.PickerColW, L.PickerRowH);
						if (RowR.B() < L.PickerView.Y - 1.f * S || RowR.Y > L.PickerView.B() + 1.f * S)
						{
							continue;
						}
						const FExoMachineRecipe* R = PickerRecipes[Pi];
						const bool bHov = bMouseInside && L.PickerView.Contains(LastMousePos) && RowR.Contains(LastMousePos);
						ExoUI::DrawRounded(Out, Base + 2, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 6.f * S,
							bHov ? FLinearColor(0.135f, 0.125f, 0.108f, 0.95f) : FLinearColor(0.095f, 0.103f, 0.120f, 0.90f),
							bHov ? ExoUI::ColAccentLine : ExoUI::ColBorder, 1.f * S);
						// "+" button
						const FRect PlusR(RowR.R() - 24.f * S, RowR.Y + (RowR.H - 20.f * S) * 0.5f, 20.f * S, 20.f * S);
						ExoUI::DrawRounded(Out, Base + 3, Geo, FVector2D(PlusR.X, PlusR.Y), FVector2D(PlusR.W, PlusR.H), 5.f * S,
							bHov ? ExoUI::ColAccent : FLinearColor(1.f, 1.f, 1.f, 0.06f), bHov ? ExoUI::ColAccentHi : ExoUI::ColBorderHi, 1.f * S);
						{
							// explicit "+" glyph (crisp at small sizes)
							const FLinearColor PlusCol = bHov ? FLinearColor(0.08f, 0.08f, 0.09f, 1.f) : ExoUI::ColText;
							const FVector2D PC = PlusR.Center();
							const float PA = 4.2f * S;
							ExoUI::DrawLine(Out, Base + 4, Geo, FVector2D(PC.X - PA, PC.Y), FVector2D(PC.X + PA, PC.Y), PlusCol, 1.8f * S);
							ExoUI::DrawLine(Out, Base + 4, Geo, FVector2D(PC.X, PC.Y - PA), FVector2D(PC.X, PC.Y + PA), PlusCol, 1.8f * S);
						}
						const float TxtW = RowR.W - 34.f * S - 8.f * S;
						const bool bRare = ExoIndustry::IsAdvancedRecipe(*R);
						DrawTextC(Out, Base + 3, Geo, RowR.X + 8.f * S, RowR.Y + 11.f * S, ExoUI::Ellipsize(ExoIndustry::RecipeName(*R), 11.5f * S, true, TxtW), 11.5f * S, bRare ? ExoUI::ColCyan : ExoUI::ColText, true);
						ExoIndustry::GetRecipeIngredients(*R, Ings);
						const FString IngTxt = JoinIngredients(Ings);
						DrawTextC(Out, Base + 3, Geo, RowR.X + 8.f * S, RowR.Y + 24.f * S, ExoUI::Ellipsize(IngTxt, 9.5f * S, false, TxtW), 9.5f * S, bRare ? FLinearColor(0.62f, 0.80f, 0.90f, 1.f) : ExoUI::ColTextDim, false);
					}
					Out.PopClip();
				}

				// ---- input / output inventories ----
				if (Def.InputSlots > 0)
				{
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(L.InputGridPos.X, L.InputGridPos.Y - 16.f * S), EXOLOC("ВХОД", "INPUT"), 10.f * S, ExoUI::ColTextFaint, true);
				}
				if (Def.OutputSlots > 0)
				{
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(L.OutputGridPos.X, L.OutputGridPos.Y - 16.f * S), EXOLOC("ВЫХОД", "OUTPUT"), 10.f * S, ExoUI::ColTextFaint, true);
				}

				// hint block on the right of the grids
				{
					TArray<FString> Lines;
					const FString Hint = EXOLOC("Перетаскивайте предметы между инвентарём и слотами. Ctrl+ЛКМ — разделить стопку.", "Drag items between the inventory and the slots. Ctrl+LMB — split a stack.");
					WrapText(Hint, 10.5f * S, false, L.InfoTextW, 4, Lines);
					float TY = L.InfoTextPos.Y + 4.f * S;
					for (const FString& Line : Lines)
					{
						ExoUI::DrawText(Out, Base + 2, Geo, FVector2D(L.InfoTextPos.X, TY), Line, 10.5f * S, ExoUI::ColTextDim, false);
						TY += 14.f * S;
					}
					// small "in / out" summary
					TY += 6.f * S;
					int32 InCount = 0, OutCount = 0;
					for (const FExoItemStack& It : Block.InputItems) { if (!It.IsEmpty()) ++InCount; }
					for (const FExoItemStack& It : Block.OutputItems) { if (!It.IsEmpty()) ++OutCount; }
					ExoUI::DrawText(Out, Base + 2, Geo, FVector2D(L.InfoTextPos.X, TY), FString::Printf(TEXT("%s: %d / %d"), *EXOLOC("Вход занят", "Input used"), InCount, Def.InputSlots), 10.5f * S, ExoUI::ColTextFaint, false);
					TY += 14.f * S;
					ExoUI::DrawText(Out, Base + 2, Geo, FVector2D(L.InfoTextPos.X, TY), FString::Printf(TEXT("%s: %d / %d"), *EXOLOC("Выход занят", "Output used"), OutCount, Def.OutputSlots), 10.5f * S, ExoUI::ColTextFaint, false);
				}

				if (!bAsm)
				{
					// refiner info card: state / recipe / output / power
					DrawCard(Out, Base, Geo, S, L.CardD);
					const float RX = L.CardD.X + 16.f * S;
					const float RR = L.CardD.R() - 16.f * S;
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(RX, L.CardD.Y + 10.f * S), EXOLOC("СОСТОЯНИЕ ПЕРЕРАБОТЧИКА", "REFINER STATUS"), 10.f * S, ExoUI::ColTextFaint, true);
					const FExoMachineRecipe* Recipe = Block.CurrentRecipe.IsNone() ? nullptr : ExoIndustry::FindRecipe(Block.CurrentRecipe);
					const FString RecipeTxt = Recipe ? ExoIndustry::RecipeName(*Recipe) : EXOLOC("Нет рецепта", "No recipe");
					FString InOutTxt = TEXT("—");
					if (Recipe)
					{
						TArray<FExoCraftIngredient> Ings;
						ExoIndustry::GetRecipeIngredients(*Recipe, Ings);
						InOutTxt = FString::Printf(TEXT("%s -> %d× %s"), *JoinIngredients(Ings), FMath::Max(1, Recipe->OutputCount), *ExoItems::DisplayName(Recipe->OutputItem));
					}
					DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardD.Y + 36.f * S, EXOLOC("Состояние", "State"), St.Label, St.Color);
					DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardD.Y + 57.f * S, EXOLOC("Текущий рецепт", "Current recipe"), RecipeTxt, Recipe ? ExoUI::ColText : ExoUI::ColTextDim, Recipe != nullptr);
					DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardD.Y + 78.f * S, EXOLOC("Переработка", "Process"), InOutTxt, ExoUI::ColTextDim, false);
					DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardD.Y + 98.f * S, EXOLOC("Потребление", "Consumption"), FmtW(Recipe ? Recipe->PowerW : Def.PowerUseW), ExoUI::ColTextDim, false);
				}
				break;
			}
			case 5: // ---------------------------------------------------------------- Container
			{
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(L.FilterRow.X, L.FilterRow.Y + 2.f * S), EXOLOC("ФИЛЬТР ПРИЁМА", "ACCEPT FILTER"), 10.f * S, ExoUI::ColTextFaint, true);
				PaintChips(Out, Base + 2, Geo);

				int32 Used = 0;
				for (const FExoItemStack& It : Block.InputItems)
				{
					if (!It.IsEmpty())
					{
						++Used;
					}
				}
				const int32 Cap = FMath::Max(1, Def.InputSlots);
				const float Frac = FMath::Clamp((float)Used / (float)Cap, 0.f, 1.f);
				DrawCard(Out, Base, Geo, S, L.CardA);
				const float CY = L.CardA.Y + 15.f * S;
				DrawTextC(Out, Base + 1, Geo, L.CardA.X + 16.f * S, CY, FString::Printf(TEXT("%s: %d / %d %s"), *EXOLOC("Занято", "Used"), Used, Def.InputSlots, *EXOLOC("слотов", "slots")), 12.f * S, ExoUI::ColText, true);
				DrawTextC(Out, Base + 1, Geo, L.CardA.R() - 16.f * S, CY, FString::Printf(TEXT("%d %%"), FMath::RoundToInt(Frac * 100.f)), 12.f * S, ExoUI::ColAccentHi, true, 1.0f);
				DrawBar(Out, Base + 1, Geo, S, L.BarA, Frac, ExoUI::ColAccent);

				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(L.StorageView.X, L.StorageView.Y + 2.f * S), EXOLOC("ХРАНИЛИЩЕ", "STORAGE"), 10.f * S, ExoUI::ColTextFaint, true);
				const int32 N = FMath::Clamp(Def.InputSlots, 0, 64);
				const int32 Cols = N > 16 ? 6 : (N > 8 ? 5 : 4);
				const int32 Rows = FMath::Max(1, FMath::DivideAndRoundUp(FMath::Max(N, 1), Cols));
				const float GridH = (float)Rows * L.SlotCell + (float)(Rows - 1) * L.SlotGap;
				float HintY = L.StorageView.Y + 18.f * S + GridH + 10.f * S;
				TArray<FString> Lines;
				WrapText(EXOLOC("Перетащите предмет в инвентарь, чтобы забрать его из контейнера. Фильтр ограничивает предметы, которые принимает контейнер.", "Drag an item into the inventory to take it out of the container. The filter limits which items the container accepts."), 10.5f * S, false, L.CardA.W, 2, Lines);
				for (const FString& Line : Lines)
				{
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(L.StorageView.X, HintY), Line, 10.5f * S, ExoUI::ColTextDim, false);
					HintY += 14.f * S;
				}
				break;
			}
			case 6: // ---------------------------------------------------------------- Conveyor / pipe
			{
				// network info
				TArray<int32> ConnectedDevices;
				int32 ConnectedBlocks = 0;
				for (int32 i = 0; i < Struct.Blocks.Num(); ++i)
				{
					if (i == BlockIdx || !Struct.Blocks[i].IsComplete())
					{
						continue;
					}
					const FExoBlockDef* OD = ExoBlocks::Find(Struct.Blocks[i].DefId);
					if (!OD || !(OD->bStoresItems || OD->bIsPipe))
					{
						continue;
					}
					if (ExoItemNetwork::AreBlocksConnected(Struct, BlockIdx, i))
					{
						++ConnectedBlocks;
						if (OD->bStoresItems)
						{
							ConnectedDevices.Add(i);
						}
					}
				}

				DrawCard(Out, Base, Geo, S, L.CardA);
				const float RX = L.CardA.X + 16.f * S;
				const float RR = L.CardA.R() - 16.f * S;
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(RX, L.CardA.Y + 12.f * S), EXOLOC("ТРУБОПРОВОД", "CONVEYOR PIPE"), 10.f * S, ExoUI::ColTextFaint, true);
				const FString SectionTxt = Struct.GridKind == 0
					? EXOLOC("100 см · большая сетка", "100 cm · big grid")
					: EXOLOC("25 см · малая сетка", "25 cm · small grid");
				DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardA.Y + 40.f * S, EXOLOC("Секция", "Section"), SectionTxt, ExoUI::ColText);
				DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardA.Y + 62.f * S, EXOLOC("Подключено блоков", "Connected blocks"), FString::FromInt(ConnectedBlocks), ExoUI::ColText);
				DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardA.Y + 84.f * S, EXOLOC("Устройств в сети", "Devices in network"), FString::FromInt(ConnectedDevices.Num()), ExoUI::ColText);
				DrawInfoRow(Out, Base + 1, Geo, S, RX, RR, L.CardA.Y + 106.f * S, EXOLOC("Состояние", "State"), St.Label, St.Color);
				ExoUI::DrawRect(Out, Base + 1, Geo, FVector2D(RX, L.CardA.Y + 124.f * S), FVector2D(RR - RX, 1.f * S), ExoUI::ColBorder);
				TArray<FString> Lines;
				WrapText(EXOLOC("Трубопровод передаёт предметы между подключёнными блоками автоматически: продукция машин и контейнеров отправляется в принимающие устройства согласно их фильтрам.", "The pipe moves items between connected blocks automatically: outputs of machines and containers are delivered to accepting devices according to their filters."), 11.f * S, false, RR - RX, 5, Lines);
				float TY = L.CardA.Y + 136.f * S;
				for (const FString& Line : Lines)
				{
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(RX, TY), Line, 11.f * S, ExoUI::ColTextDim, false);
					TY += 15.f * S;
				}

				// connected devices list
				DrawCard(Out, Base, Geo, S, L.CardB);
				ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(RX, L.CardB.Y + 12.f * S), EXOLOC("ПОДКЛЮЧЁННЫЕ УСТРОЙСТВА", "CONNECTED DEVICES"), 10.f * S, ExoUI::ColTextFaint, true);
				if (ConnectedDevices.Num() == 0)
				{
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(RX, L.CardB.Y + 36.f * S), EXOLOC("Нет подключённых машин и контейнеров", "No machines or containers connected"), 11.5f * S, ExoUI::ColTextDim, false);
				}
				float LY = L.CardB.Y + 34.f * S;
				int32 Shown = 0;
				for (int32 DevIdx : ConnectedDevices)
				{
					if (Shown >= 5 || LY + 22.f * S > L.CardB.B() - 6.f * S)
					{
						break;
					}
					if (!Struct.Blocks.IsValidIndex(DevIdx))
					{
						continue;
					}
					const FExoBlockInstance& DB = Struct.Blocks[DevIdx];
					const FExoBlockDef* DD = ExoBlocks::Find(DB.DefId);
					if (!DD)
					{
						continue;
					}
					const FStateInfo DS = StateOfBlock(Struct, DevIdx);
					ExoUI::DrawItemIcon(Out, Base + 2, Geo, FVector2D(RX + 10.f * S, LY + 10.f * S), 20.f * S, DD->IconId, DD->Tint, 1.f);
					ExoUI::DrawText(Out, Base + 2, Geo, FVector2D(RX + 26.f * S, LY + 3.f * S), ExoUI::Ellipsize(FString::Printf(TEXT("#%d  %s"), DevIdx, *ExoBlocks::DisplayName(DD->Id)), 11.5f * S, false, RR - RX - 26.f * S - 110.f * S), 11.5f * S, ExoUI::ColText, false);
					// input / output port hint
					const FString Role = EXOLOC("порт", "port");
					DrawTextC(Out, Base + 2, Geo, RR - 4.f * S, LY + 10.f * S, Role, 10.f * S, ExoUI::ColTextFaint, false, 1.0f);
					ExoUI::DrawCircle(Out, Base + 2, Geo, FVector2D(RR - 12.f * S, LY + 10.f * S), 3.f * S, DS.Color);
					LY += 22.f * S;
					++Shown;
				}
				if (ConnectedDevices.Num() > Shown)
				{
					DrawTextC(Out, Base + 1, Geo, RX, LY + 8.f * S, FString::Printf(TEXT("+%d %s"), ConnectedDevices.Num() - Shown, *EXOLOC("ещё", "more")), 10.5f * S, ExoUI::ColTextFaint, false);
				}
				break;
			}
			default: // ---------------------------------------------------------------- Generic functional block
			{
				DrawCard(Out, Base, Geo, S, L.CardA);
				DrawInfoRow(Out, Base + 1, Geo, S, InX, InR, L.CardA.Y + 24.f * S, EXOLOC("Состояние", "State"), St.Label, St.Color);
				DrawInfoRow(Out, Base + 1, Geo, S, InX, InR, L.CardA.Y + 48.f * S, EXOLOC("Питание", "Power"), FmtW(Def.PowerUseW), ExoUI::ColTextDim, false);
				TArray<FString> Lines;
				WrapText(ExoBlocks::Description(Def.Id), 11.5f * S, false, L.CardA.W - 32.f * S, 4, Lines);
				float TY = L.CardA.Y + 70.f * S;
				for (const FString& Line : Lines)
				{
					ExoUI::DrawText(Out, Base + 1, Geo, FVector2D(InX, TY), Line, 11.5f * S, ExoUI::ColTextDim, false);
					TY += 15.f * S;
				}
				break;
			}
			}

			// block inventory slots (input / output / container storage) - the player inventory column paints its own grid
			PaintSlots(Out, Base + 6, Geo);
		}

		void PaintPlayerColumn(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo) const
		{
			const FCPLayout& L = Layout;
			const float S = L.S;
			const int32 L0 = Base;
			const float X = L.InvCol.X;
			// title + usage
			DrawTextC(Out, L0 + 1, Geo, X, L.InvCol.Y + 9.f * S, EXOLOC("Инвентарь", "Inventory"), 14.f * S, ExoUI::ColText, true);
			if (const AExoPlayerController* PC = GetPC())
			{
				if (const UExoInventoryComponent* Inv = PC->GetInventory())
				{
					const TArray<FExoItemStack>& Slots = Inv->GetSlots();
					int32 Used = 0;
					for (const FExoItemStack& It : Slots)
					{
						if (!It.IsEmpty())
						{
							++Used;
						}
					}
					DrawTextC(Out, L0 + 1, Geo, L.InvCol.R(), L.InvCol.Y + 9.f * S, FString::Printf(TEXT("%d / %d"), Used, Slots.Num()), 11.f * S, ExoUI::ColTextDim, false, 1.0f);
				}
			}

			// slot grid
			const float Cell = 38.f * S;
			const float Gap = 3.f * S;
			const int32 NumSlots = UExoInventoryComponent::NumSlots;
			for (const FSlotVis& V : L.Slots)
			{
				if (V.Inv != 2)
				{
					continue;
				}
				const FExoItemStack St = GetSlotStack(V);
				const bool bHover = bMouseInside && Layout.Panel.Contains(LastMousePos) && V.Rect.Contains(LastMousePos);
				const bool bSource = bDragCandidate && V.Inv == DragInv && V.Slot == DragSlot;
				bool bValid = false;
				if (bDragging)
				{
					bValid = IsValidDropTarget(V.Inv, V.Slot);
				}
				FLinearColor Fill = bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot;
				FLinearColor Border = bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder;
				float BW = 1.f * S;
				if (bSource)
				{
					Border = ExoUI::ColAccent;
					BW = 1.5f * S;
				}
				else if (bValid)
				{
					Fill = FLinearColor(ExoUI::ColGreen.R, ExoUI::ColGreen.G, ExoUI::ColGreen.B, 0.16f);
					Border = ExoUI::ColGreen;
					BW = 1.5f * S;
				}
				ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(V.Rect.X, V.Rect.Y), FVector2D(V.Rect.W, V.Rect.H), 7.f * S, Fill, Border, BW);
				if (!St.IsEmpty())
				{
					const FExoItemDef* Def = ExoItems::Find(St.ItemId);
					const float IconA = (bSource && bDragging) ? 0.35f : 1.f;
					ExoUI::DrawItemIcon(Out, L0 + 2, Geo, V.Rect.Center(), Cell * 0.72f, Def ? Def->IconId : FName(TEXT("misc")), Def ? Def->Tint : FLinearColor::White, IconA);
					if (St.Count > 1)
					{
						ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(V.Rect.R() - 4.f * S, V.Rect.B() - 4.f * S), FString::FromInt(St.Count), 9.5f * S, FLinearColor(1.f, 1.f, 1.f, IconA), true, 1.0f, true);
					}
				}
			}
			(void)NumSlots;
			(void)Cell;
			(void)Gap;

			// tips under the grid
			const float GridBottom = L.PlayerGridPos.Y + 6.f * Cell + 5.f * Gap;
			float TY = GridBottom + 14.f * S;
			const float TW = L.InvCol.W;
			TArray<FString> Lines;
			WrapText(EXOLOC("Перетащите предмет на слот устройства, чтобы положить его, или в инвентарь, чтобы забрать.", "Drag an item onto a device slot to insert it, or into the inventory to take it out."), 10.5f * S, false, TW, 3, Lines);
			for (const FString& Line : Lines)
			{
				ExoUI::DrawText(Out, L0 + 1, Geo, FVector2D(X, TY), Line, 10.5f * S, ExoUI::ColTextDim, false);
				TY += 14.f * S;
			}
			TY += 6.f * S;
			Lines.Reset();
			WrapText(EXOLOC("Ctrl+ЛКМ при перетаскивании — перенести половину стопки.", "Hold Ctrl while dragging to move half of the stack."), 10.5f * S, false, TW, 3, Lines);
			for (const FString& Line : Lines)
			{
				ExoUI::DrawText(Out, L0 + 1, Geo, FVector2D(X, TY), Line, 10.5f * S, ExoUI::ColTextFaint, false);
				TY += 14.f * S;
			}
		}

		/** Paints every slot in the layout (block input/output grids + player inventory) with drag highlighting. */
		void PaintSlots(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo) const
		{
			const FCPLayout& L = Layout;
			const float S = L.S;
			for (const FSlotVis& V : L.Slots)
			{
				if (V.Inv == 2)
				{
					continue; // player inventory column paints its own grid (PaintPlayerColumn)
				}
				const bool bHover = bMouseInside && Layout.Panel.Contains(LastMousePos) && V.Rect.Contains(LastMousePos);
				const bool bSource = bDragCandidate && V.Inv == DragInv && V.Slot == DragSlot;
				bool bValid = false;
				if (bDragging)
				{
					bValid = IsValidDropTarget(V.Inv, V.Slot);
				}
				FLinearColor Fill = bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot;
				FLinearColor Border = bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder;
				float BW = 1.f * S;
				if (bSource)
				{
					Border = ExoUI::ColAccent;
					BW = 1.5f * S;
				}
				else if (bValid)
				{
					Fill = FLinearColor(ExoUI::ColGreen.R, ExoUI::ColGreen.G, ExoUI::ColGreen.B, 0.16f);
					Border = ExoUI::ColGreen;
					BW = 1.5f * S;
				}
				ExoUI::DrawRounded(Out, Base, Geo, FVector2D(V.Rect.X, V.Rect.Y), FVector2D(V.Rect.W, V.Rect.H), 7.f * S, Fill, Border, BW);
				const FExoItemStack St = GetSlotStack(V);
				if (!St.IsEmpty())
				{
					const FExoItemDef* Def = ExoItems::Find(St.ItemId);
					const float IconA = (bSource && bDragging) ? 0.35f : 1.f;
					ExoUI::DrawItemIcon(Out, Base + 1, Geo, V.Rect.Center(), V.Rect.W * 0.72f, Def ? Def->IconId : FName(TEXT("misc")), Def ? Def->Tint : FLinearColor::White, IconA);
					if (St.Count > 1)
					{
						const float FontPx = (V.Inv == 2 ? 9.5f : 10.5f) * S;
						ExoUI::DrawText(Out, Base + 2, Geo, FVector2D(V.Rect.R() - 4.f * S, V.Rect.B() - 4.f * S), FString::FromInt(St.Count), FontPx, FLinearColor(1.f, 1.f, 1.f, IconA), true, 1.0f, true);
					}
				}
			}
		}

		void PaintTooltip(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo) const
		{
			const FCPLayout& L = Layout;
			if (!L.Panel.Contains(LastMousePos))
			{
				return;
			}
			// Do not show a tooltip over buttons/chips/picker/queue rows: only over inventory slots.
			const int32 SlotIdx = HitSlot(LastMousePos);
			if (SlotIdx == INDEX_NONE)
			{
				return;
			}
			const FSlotVis& V = L.Slots[SlotIdx];
			const FExoItemStack St = GetSlotStack(V);
			if (St.IsEmpty())
			{
				return;
			}
			const FExoItemDef* Def = ExoItems::Find(St.ItemId);
			const float S = L.S;
			const FString Name = ExoItems::DisplayName(St.ItemId);
			const FString CountTxt = St.Count > 1 ? FString::Printf(TEXT("×%d"), St.Count) : FString();
			const FString Desc = Def ? Def->Description : FString();

			const float MaxW = 236.f * S;
			const float NameFont = 12.5f * S;
			const float DescFont = 10.5f * S;
			const float CountW = CountTxt.IsEmpty() ? 0.f : (float)ExoUI::MeasureText(CountTxt, 11.5f * S, true).X;
			const float NameW = (float)ExoUI::MeasureText(Name, NameFont, true).X;
			const float InnerW = FMath::Clamp(FMath::Max(NameW + CountW + (CountW > 0.f ? 10.f * S : 0.f), 120.f * S), 120.f * S, MaxW);
			TArray<FString> DescLines;
			if (!Desc.IsEmpty())
			{
				WrapText(Desc, DescFont, false, InnerW, 3, DescLines);
			}
			const float Pad = 10.f * S;
			float H = Pad + 17.f * S + Pad;
			if (DescLines.Num() > 0)
			{
				H += 3.f * S + (float)DescLines.Num() * 13.5f * S;
			}
			const float W = InnerW + Pad * 2.f;
			float TX = (float)LastMousePos.X + 18.f * S;
			float TY = (float)LastMousePos.Y + 18.f * S;
			if (TX + W > (float)L.Size.X - 8.f * S)
			{
				TX = (float)LastMousePos.X - W - 10.f * S;
			}
			if (TY + H > (float)L.Size.Y - 8.f * S)
			{
				TY = (float)LastMousePos.Y - H - 10.f * S;
			}
			TX = FMath::Max(6.f * S, TX);
			TY = FMath::Max(6.f * S, TY);

			ExoUI::DrawShadow(Out, Layer, Geo, FVector2D(TX, TY), FVector2D(W, H), 8.f * S, 10.f * S, 0.40f);
			ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(TX, TY), FVector2D(W, H), 8.f * S, FLinearColor(0.055f, 0.062f, 0.075f, 0.97f), ExoUI::ColBorderHi, 1.f * S);
			DrawTextC(Out, Layer + 2, Geo, TX + Pad, TY + Pad + 7.f * S, Name, NameFont, ExoUI::ColText, true);
			if (!CountTxt.IsEmpty())
			{
				DrawTextC(Out, Layer + 2, Geo, TX + W - Pad, TY + Pad + 7.f * S, CountTxt, 11.5f * S, ExoUI::ColAccentHi, true, 1.0f);
			}
			float LY = TY + Pad + 17.f * S;
			for (int32 i = 0; i < DescLines.Num(); ++i)
			{
				if (i == 0)
				{
					LY += 3.f * S;
				}
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(TX + Pad, LY), DescLines[i], DescFont, ExoUI::ColTextDim, false);
				LY += 13.5f * S;
			}
		}

		float DrawKeyHint(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Key, const FString& Desc) const
		{
			const float S = Layout.S;
			const float KeyFont = 10.f * S;
			const float DescFont = 11.f * S;
			const float KW = FMath::Max(20.f * S, (float)ExoUI::MeasureText(Key, KeyFont, true).X + 11.f * S);
			const float KH = 18.f * S;
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(X, CenterY - KH * 0.5f), FVector2D(KW, KH), 4.5f * S, ExoUI::ColSlotHi, ExoUI::ColBorderHi, 1.f * S);
			DrawTextC(Out, Layer + 1, Geo, X + KW * 0.5f, CenterY, Key, KeyFont, ExoUI::ColText, true, 0.5f);
			const float DX = X + KW + 5.f * S;
			const float DW = DrawTextC(Out, Layer + 1, Geo, DX, CenterY, Desc, DescFont, ExoUI::ColTextDim, false);
			return DX + DW;
		}

	private:
		// ---- bound UI ----
		TWeakObjectPtr<UExoUISubsystem> UI;

		// ---- mouse / drag state ----
		mutable FVector2D LastMousePos = FVector2D::ZeroVector;
		mutable bool bMouseInside = false;
		mutable int32 SelectedSlotIdx = INDEX_NONE;
		int32 DragInv = -1;
		int32 DragSlot = -1;
		FName DragItem = NAME_None;
		int32 DragCount = 0;
		bool DragSplit = false;
		bool bDragCandidate = false;
		bool bDragging = false;
		FVector2D DragStart = FVector2D::ZeroVector;
		mutable FVector2D DragPos = FVector2D::ZeroVector;

		// ---- scroll offsets (clamped in ComputeLayout) ----
		mutable float SideScroll = 0.f;
		mutable float QueueScroll = 0.f;
		mutable float PickerScroll = 0.f;

		// ---- cached layout / filtered views ----
		mutable FCPLayout Layout;
		mutable TArray<int32> FuncIndices;
		mutable TArray<const FExoMachineRecipe*> PickerRecipes;
	};

} // namespace ExoControlPanelPrivate

using namespace ExoControlPanelPrivate;

namespace ExoUI
{
	TSharedRef<SWidget> CreateControlPanelWidget(UExoUISubsystem* UISubsystem)
	{
		return SNew(SExoControlPanel, UISubsystem);
	}
}
