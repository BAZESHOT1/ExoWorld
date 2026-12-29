// ExoWorld UI — Stage 5.2 base control panel modal (Agent UI-BASE).
// One custom-painted SLeafWidget fills the viewport and draws the centred dark-glass window (≈1500×900·S, clamped to
// 1280×720 .. 2560×1440): header (title, structure #id, owner badge, power-balance pill, close [Esc]), a prominent
// top mode switch [Обзор] [Крафт компонентов] [Инвентари] [Доступ] (selected tab orange) and a scrollable sidebar
// visible on EVERY tab: functional / storage blocks of the structure (icon, name, state dot, quick metric) followed by
// the construction blocks grouped by family with counts.
//   Tab 0 «Обзор»              — summary cards from ExoBase::GatherBase (inventory weight, stored energy, block count,
//                                power balance, storages) + respawn point add/remove + base/rights summary.
//   Tab 1 «Крафт компонентов»  — all 16 assembler recipes (10 regular + 6 rare) with ingredient availability in the
//                                base storages (green enough / red missing), queue total across capable assemblers and
//                                «−» / «+» buttons (AdjustQueue, Ctrl/Shift = ±10) + assemblers summary strip.
//   Tab 2 «Инвентари»          — storage A grid, target storage B grid (Shift/right-click a sidebar block to choose B,
//                                swap button) + machine details strip + player inventory (8×6 + hotbar row). Drag & drop:
//                                base↔base → MoveItemBetween, base↔player → MoveItem, Ctrl = half stack (min 1).
//   Tab 3 «Доступ»             — access mode chips (SetAccess) + player list (Client_ReceivePlayerList) with per-player
//                                [Использование] / [Стройка ±50 м] toggle chips (SetPlayerAccess flags 1/2) + revoke for
//                                offline granted ids. Owner-only controls; non-owners see read-only info.
// Every action goes through UExoConstructionSubsystem::SendRequest (server authoritative, no optimistic mutation).
// All data is read live from the client-synced structure snapshot in OnPaint (one repaint per frame while open).
// Text goes through EXOLOC(Ru, En). QA hooks live in UI/ExoUISubsystem.cpp (ExoBasePanel / ExoBasePanelTab / cvars).
#include "UI/ExoUIWidgets.h"
#include "UI/ExoUISubsystem.h"
#include "UI/ExoUIStyle.h"
#include "UI/ExoLocalization.h"

#include "Character/ExoPlayerController.h"
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoItemNetwork.h"
#include "Core/ExoLog.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoProfileComponent.h"

#include "Widgets/SLeafWidget.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Clipping.h"
#include "Rendering/DrawElements.h"
#include "Engine/World.h"

// Named namespace (not anonymous) so unity builds never collide with the other UI translation units' helpers.
namespace ExoBasePanelPrivate
{
	// ====================================================================================================================
	// Small helpers
	// ====================================================================================================================
	FORCEINLINE FLinearColor WithA(const FLinearColor& C, float Alpha)
	{
		return FLinearColor(C.R, C.G, C.B, C.A * Alpha);
	}

	struct FBPRect
	{
		float X = 0.f, Y = 0.f, W = 0.f, H = 0.f;
		FBPRect() {}
		FBPRect(float InX, float InY, float InW, float InH) : X(InX), Y(InY), W(InW), H(InH) {}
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
			TArray<FString> Words;
			Paragraphs[ParaIdx].ParseIntoArray(Words, TEXT(" "), true);
			if (Words.Num() == 0)
			{
				if (OutLines.Num() >= MaxLines) { bTruncated = true; break; }
				OutLines.Add(FString());
				continue;
			}
			FString Cur;
			for (int32 WI = 0; WI < Words.Num(); ++WI)
			{
				const FString& W = Words[WI];
				const FString Try = Cur.IsEmpty() ? W : Cur + TEXT(" ") + W;
				if (static_cast<float>(ExoUI::MeasureText(Try, SizePx, bBold).X) <= MaxWidth)
				{
					Cur = Try;
					continue;
				}
				if (Cur.IsEmpty())
				{
					if (OutLines.Num() >= MaxLines) { bTruncated = true; break; }
					OutLines.Add(ExoUI::Ellipsize(W, SizePx, bBold, MaxWidth));
					continue;
				}
				if (OutLines.Num() >= MaxLines) { bTruncated = true; break; }
				OutLines.Add(Cur);
				Cur = W;
			}
			if (bTruncated)
			{
				break;
			}
			if (!Cur.IsEmpty())
			{
				if (OutLines.Num() >= MaxLines) { bTruncated = true; break; }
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

	FString FmtKg(float Kg)
	{
		return FString::Printf(TEXT("%s %s"), *FmtNum(Kg, 1), *EXOLOC("кг", "kg"));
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

	FString FamilyLabel(EExoBlockFamily F)
	{
		switch (F)
		{
		case EExoBlockFamily::Block:             return EXOLOC("Блоки", "Blocks");
		case EExoBlockFamily::Wall:              return EXOLOC("Стены", "Walls");
		case EExoBlockFamily::Floor:             return EXOLOC("Полы", "Floors");
		case EExoBlockFamily::Ceiling:           return EXOLOC("Потолки", "Ceilings");
		case EExoBlockFamily::Corner:            return EXOLOC("Углы", "Corners");
		case EExoBlockFamily::Stairs:            return EXOLOC("Ступени", "Stairs");
		case EExoBlockFamily::Slope:             return EXOLOC("Скаты", "Slopes");
		case EExoBlockFamily::Frame:             return EXOLOC("Каркасы", "Frames");
		case EExoBlockFamily::Pipe:              return EXOLOC("Трубопровод", "Pipes");
		case EExoBlockFamily::Container:         return EXOLOC("Контейнеры", "Containers");
		case EExoBlockFamily::Battery:           return EXOLOC("Аккумуляторы", "Batteries");
		case EExoBlockFamily::Solar:             return EXOLOC("Солнечные панели", "Solar panels");
		case EExoBlockFamily::Refiner:           return EXOLOC("Переработчики", "Refiners");
		case EExoBlockFamily::Assembler:         return EXOLOC("Сборщики", "Assemblers");
		case EExoBlockFamily::AssemblerAdvanced: return EXOLOC("Продвинутые сборщики", "Advanced assemblers");
		case EExoBlockFamily::WindTurbine:       return EXOLOC("Ветрогенераторы", "Wind turbines");
		case EExoBlockFamily::HydroTurbine:      return EXOLOC("Гидрогенераторы", "Hydro generators");
		case EExoBlockFamily::BasePanel:         return EXOLOC("Панели базы", "Base panels");
		case EExoBlockFamily::Wheel:             return EXOLOC("Колёса", "Wheels");
		case EExoBlockFamily::Track:             return EXOLOC("Гусеницы", "Tracks");
		default:                                 return EXOLOC("Устройства", "Devices");
		}
	}

	FString InvKindLabel(const FExoBlockDef& Def, int32 InvKind)
	{
		if (InvKind == 1)
		{
			return EXOLOC("Выход", "Output");
		}
		if (Def.OutputSlots > 0)
		{
			return Def.Family == EExoBlockFamily::Refiner ? EXOLOC("Вход переработчика", "Refiner input") : EXOLOC("Вход сборщика", "Assembler input");
		}
		return EXOLOC("Контейнер", "Container");
	}

	FString AccessModeLabel(int32 Mode)
	{
		switch (Mode)
		{
		case 0:  return EXOLOC("Частный", "Private");
		case 1:  return EXOLOC("Общий доступ", "Public use");
		default: return EXOLOC("Публичная стройка", "Public build");
		}
	}

	FString AccessModeHint(int32 Mode)
	{
		switch (Mode)
		{
		case 0:  return EXOLOC("Только владелец и игроки из списка доступа", "Only the owner and players on the access list");
		case 1:  return EXOLOC("Все могут пользоваться блоками и хранилищами базы", "Everyone can use the base blocks and storages");
		default: return EXOLOC("Все могут пользоваться базой и строить рядом с ней", "Everyone can use the base and build around it");
		}
	}

	/** Functional / storage blocks listed individually in the sidebar (pipes and plain construction go to the groups). */
	bool IsListedFunctional(const FExoBlockDef& Def)
	{
		if (Def.Family == EExoBlockFamily::PilotSeat)
		{
			return true; // Stage 5.4: the pilot seat is always listed individually in the sidebar
		}
		if (!Def.bFunctional && !Def.bStoresItems)
		{
			return false;
		}
		if (Def.Family == EExoBlockFamily::Pipe || Def.bIsPipe)
		{
			return false;
		}
		return true;
	}

	bool IsAssemblerDef(const FExoBlockDef& Def)
	{
		return Def.Family == EExoBlockFamily::Assembler || Def.Family == EExoBlockFamily::AssemblerAdvanced;
	}

	bool IsMachineDef(const FExoBlockDef& Def)
	{
		return Def.Family == EExoBlockFamily::Refiner || IsAssemblerDef(Def);
	}

	struct FPBState
	{
		FLinearColor Color = FLinearColor(0.68f, 0.70f, 0.74f, 1.f);
		FString Label;
		FString Metric;
	};

	FPBState PBStateOfBlock(const FExoStructure& S, int32 BlockIndex)
	{
		FPBState Out;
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
			return Out;
		}
		if (IsMachineDef(*Def))
		{
			Out.Color = MachineStateColor(B.MachineState);
			Out.Label = MachineStateLabel(B.MachineState);
			const float Prog = (B.MachineState == EExoMachineState::Working && B.ProgressTotal > 0.001f) ? FMath::Clamp(B.ProgressSeconds / B.ProgressTotal, 0.f, 1.f) : 0.f;
			int32 Q = 0;
			for (const FExoQueueItem& It : B.Queue)
			{
				Q += FMath::Max(0, It.Count);
			}
			if (IsAssemblerDef(*Def) && Q > 0)
			{
				Out.Metric = FString::Printf(TEXT("+%d"), Q);
			}
			else if (Prog > 0.001f)
			{
				Out.Metric = FString::Printf(TEXT("%d%%"), FMath::RoundToInt(Prog * 100.f));
			}
		}
		else if (Def->bGeneratesPower || Def->Family == EExoBlockFamily::Solar || Def->Family == EExoBlockFamily::WindTurbine)
		{
			Out.Color = B.OutPowerW > 0.5f ? ExoUI::ColGreen : ExoUI::ColStatOrange;
			Out.Label = B.OutPowerW > 0.5f ? EXOLOC("Генерация", "Generating") : EXOLOC("Ожидание", "Idle");
			Out.Metric = FmtW(B.OutPowerW);
		}
		else if (Def->bStoresPower || Def->Family == EExoBlockFamily::Battery)
		{
			Out.Metric = FmtWh(B.ChargeWh);
			if (B.ChargeW > 0.5f)
			{
				Out.Color = ExoUI::ColGreen;
				Out.Label = EXOLOC("Заряд", "Charging");
			}
			else if (B.DischargeW > 0.5f)
			{
				Out.Color = ExoUI::ColStatOrange;
				Out.Label = EXOLOC("Разряд", "Discharging");
			}
			else
			{
				Out.Color = ExoUI::ColTextDim;
				Out.Label = EXOLOC("Ожидание", "Idle");
			}
		}
		else if (Def->bStoresItems)
		{
			Out.Color = ExoUI::ColGreen;
			Out.Label = EXOLOC("Хранилище", "Storage");
			int32 Count = 0;
			for (const FExoItemStack& It : B.InputItems) { if (!It.IsEmpty()) { Count += It.Count; } }
			for (const FExoItemStack& It : B.OutputItems) { if (!It.IsEmpty()) { Count += It.Count; } }
			Out.Metric = FString::Printf(TEXT("%d %s"), Count, *EXOLOC("шт", "pcs"));
		}
		else if (Def->Family == EExoBlockFamily::PilotSeat)
		{
			Out.Color = ExoUI::ColAccent;
			Out.Label = EXOLOC("Кресло пилота", "Pilot seat");
			Out.Metric = (S.bDynamic || !S.bGrounded) ? EXOLOC("Дин.", "Dyn.") : FString();
		}
		else if (Def->Family == EExoBlockFamily::BasePanel)
		{
			Out.Color = ExoUI::ColCyan;
			Out.Label = EXOLOC("Терминал базы", "Base terminal");
		}
		else if (Def->VehiclePart == EExoVehiclePart::Wheel || Def->VehiclePart == EExoVehiclePart::Track)
		{
			// Stage 5.6 vehicle units: contact state + current electric draw.
			const bool bContact = B.VehicleState.bContact != 0;
			Out.Color = bContact ? ExoUI::ColGreen : ExoUI::ColTextDim;
			Out.Label = bContact ? EXOLOC("Контакт", "Contact") : EXOLOC("В воздухе", "Airborne");
			Out.Metric = B.VehicleState.PowerW > 0.5f ? FmtW(B.VehicleState.PowerW) : FString();
		}
		else
		{
			Out.Color = ExoUI::ColGreen;
			Out.Label = EXOLOC("Работает", "Working");
		}
		return Out;
	}

	// ====================================================================================================================
	// Layout data
	// ====================================================================================================================
	struct FSideGroup
	{
		EExoBlockFamily Family = EExoBlockFamily::Block;
		int32 Count = 0;
		int32 RepBlock = INDEX_NONE;
	};

	struct FStorageRef
	{
		int32 Block = INDEX_NONE;
		int32 InSlots = 0;
		int32 OutSlots = 0;
		const FExoBlockDef* Def = nullptr;
	};

	struct FCraftRowItem
	{
		bool bHeader = false;
		const FExoMachineRecipe* Recipe = nullptr;
	};

	struct FAccessRow
	{
		int32 PlayerId = 0;
		FString Name;
		bool bOnline = false;
		bool bOwner = false;
		bool bSelf = false;
		bool bSynthetic = false; // offline granted id not present in the received player list → «Отозвать» button
	};

	struct PBPSlotVis
	{
		FBPRect Rect;
		int32 Kind = 0;          // 0 = base storage slot, 1 = player inventory slot
		int32 Block = INDEX_NONE; // base block index (Kind 0)
		int32 Inv = 0;           // 0 input/container, 1 output (Kind 0); 2 for player
		int32 Slot = INDEX_NONE; // slot index (player: 0..47; -1 = hotbar cell without a bound slot)
		bool bHotbarCell = false;
		int32 HotbarCell = INDEX_NONE;
	};

	struct FRecipeBtnVis
	{
		FBPRect Rect;
		int32 RecipeIndex = INDEX_NONE; // index into Layout.Recipes
		int32 Delta = 0;                // +1 / -1
	};

	struct FAccessChipVis
	{
		FBPRect Rect;
		int32 PlayerId = 0;
		int32 Bit = 0; // 0 = use, 1 = build, 2 = revoke (C=0,D=0)
	};

	// ====================================================================================================================
	// Stage 5.6 vehicle (Movement tab) helpers. Self-contained on purpose: ExoVeh::FormatFieldValue / FieldLabel /
	// FieldRange are implemented in ExoVehiclePhysics.cpp (parallel agent) — the panel only relies on the inline contract
	// helpers of ExoVehicleTypes.h (IsFieldApplicable / ClampFieldValue / FExoVehicleSettings::Get/Set / limit constants).
	// ====================================================================================================================
	bool VehIsDiscrete(EExoVehicleField Field)
	{
		return Field == EExoVehicleField::DriveMode || Field == EExoVehicleField::SteerMode || Field == EExoVehicleField::TrackSteerMode;
	}

	void VehFieldRange(EExoVehicleField Field, float& OutMin, float& OutMax, float& OutStep)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness:    OutMin = ExoVeh::MinStiffness; OutMax = ExoVeh::MaxStiffness; OutStep = 0.05f; break;
		case EExoVehicleField::Nonlinearity: OutMin = ExoVeh::MinNonlinearity; OutMax = ExoVeh::MaxNonlinearity; OutStep = 0.05f; break;
		case EExoVehicleField::RideHeight:   OutMin = ExoVeh::MinRideHeightBlocks; OutMax = ExoVeh::MaxRideHeightBlocks; OutStep = 0.05f; break;
		case EExoVehicleField::TirePressure: OutMin = ExoVeh::MinTirePressure; OutMax = ExoVeh::MaxTirePressure; OutStep = 0.05f; break;
		case EExoVehicleField::Grip:         OutMin = ExoVeh::MinGrip; OutMax = ExoVeh::MaxGrip; OutStep = 0.05f; break;
		case EExoVehicleField::MaxSpeedKmh:  OutMin = ExoVeh::MinSpeedKmh; OutMax = ExoVeh::MaxSpeedKmh; OutStep = 5.0f; break;
		case EExoVehicleField::DrivePowerKW: OutMin = ExoVeh::MinDrivePowerKW; OutMax = ExoVeh::MaxDrivePowerKW; OutStep = 0.25f; break;
		case EExoVehicleField::MaxSteerDeg:  OutMin = ExoVeh::MinSteerDeg; OutMax = ExoVeh::MaxSteerDeg; OutStep = 1.0f; break;
		// Stage 5.8 track steering fields (differential authority, neutral pivot 0..1, steering mode 0..3)
		case EExoVehicleField::TrackSteerStrength: OutMin = ExoVeh::MinTrackSteerStrength; OutMax = ExoVeh::MaxTrackSteerStrength; OutStep = 0.05f; break;
		case EExoVehicleField::TrackPivotSteer:    OutMin = 0.0f; OutMax = 1.0f; OutStep = 1.0f; break;
		case EExoVehicleField::TrackSteerMode:     OutMin = 0.0f; OutMax = 3.0f; OutStep = 1.0f; break;
		case EExoVehicleField::DriveMode:
		case EExoVehicleField::SteerMode:    OutMin = 0.0f; OutMax = 3.0f; OutStep = 1.0f; break;
		default:                             OutMin = 0.0f; OutMax = 1.0f; OutStep = 0.05f; break;
		}
	}

	/** Snaps a raw continuous value to the field grid (Min + k*Step) and clamps it to the legal range. */
	float VehSnapValue(EExoVehicleField Field, float Raw)
	{
		float Min = 0.f, Max = 1.f, Step = 0.05f;
		VehFieldRange(Field, Min, Max, Step);
		const float Clamped = FMath::Clamp(Raw, Min, Max);
		const float K = FMath::RoundToFloat((Clamped - Min) / Step);
		return ExoVeh::ClampFieldValue(Field, Min + K * Step);
	}

	FString VehFieldLabelDisp(EExoVehicleField Field)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness:    return EXOLOC("Жёсткость подвески", "Suspension stiffness");
		case EExoVehicleField::Nonlinearity: return EXOLOC("Нелинейность пружины", "Progressive rate");
		case EExoVehicleField::RideHeight:   return EXOLOC("Высота подвески", "Ride height");
		case EExoVehicleField::TirePressure: return EXOLOC("Давление в шинах", "Tire pressure");
		case EExoVehicleField::Grip:         return EXOLOC("Сцепление", "Grip");
		case EExoVehicleField::MaxSpeedKmh:  return EXOLOC("Макс. скорость", "Max speed");
		case EExoVehicleField::DrivePowerKW: return EXOLOC("Мощность привода", "Drive power");
		case EExoVehicleField::DriveMode:    return EXOLOC("Режим привода", "Drive mode");
		case EExoVehicleField::SteerMode:    return EXOLOC("Режим руля", "Steering mode");
		case EExoVehicleField::MaxSteerDeg:  return EXOLOC("Макс. угол поворота", "Max steering angle");
		case EExoVehicleField::TrackSteerStrength: return EXOLOC("Сила поворота гусениц", "Track steering strength");
		case EExoVehicleField::TrackPivotSteer:    return EXOLOC("Разворот на месте", "Pivot turn in place");
		case EExoVehicleField::TrackSteerMode:     return EXOLOC("Режим поворота гусениц", "Track steering mode");
		default:                             return FString();
		}
	}

	FString VehChipLabelDisp(EExoVehicleField Field, int32 Value);

	FString VehFormatValueDisp(EExoVehicleField Field, const FExoVehicleSettings& Set)
	{
		const float V = Set.Get(Field);
		switch (Field)
		{
		case EExoVehicleField::Stiffness:    return FString::Printf(TEXT("%.2f"), V);
		case EExoVehicleField::Nonlinearity: return FString::Printf(TEXT("%.2f"), V);
		case EExoVehicleField::RideHeight:   return FString::Printf(TEXT("%+.2f %s"), V, *EXOLOC("бл.", "blk"));
		case EExoVehicleField::TirePressure: return FString::Printf(TEXT("%.2f %s"), V, *EXOLOC("бар", "bar"));
		case EExoVehicleField::Grip:         return FString::Printf(TEXT("%.2f"), V);
		case EExoVehicleField::MaxSpeedKmh:  return FString::Printf(TEXT("%d %s"), FMath::RoundToInt(V), *EXOLOC("км/ч", "km/h"));
		case EExoVehicleField::DrivePowerKW: return FString::Printf(TEXT("%.2f %s"), V, *EXOLOC("кВт", "kW"));
		case EExoVehicleField::MaxSteerDeg:  return FString::Printf(TEXT("%d°"), FMath::RoundToInt(V));
		case EExoVehicleField::TrackSteerStrength: return FString::Printf(TEXT("%.2f"), V);
		case EExoVehicleField::TrackPivotSteer:    return (FMath::RoundToInt(V) != 0) ? EXOLOC("Вкл", "On") : EXOLOC("Выкл", "Off");
		case EExoVehicleField::TrackSteerMode:     return VehChipLabelDisp(Field, FMath::RoundToInt(V));
		case EExoVehicleField::DriveMode:
		case EExoVehicleField::SteerMode:
		default:                             return FString::Printf(TEXT("%d"), FMath::RoundToInt(V));
		}
	}

	FString VehChipLabelDisp(EExoVehicleField Field, int32 Value)
	{
		if (Field == EExoVehicleField::DriveMode)
		{
			switch (Value)
			{
			case 0: return EXOLOC("Авто", "Auto");
			case 1: return EXOLOC("Вперёд", "Forward");
			case 2: return EXOLOC("Реверс", "Reverse");
			default: return EXOLOC("Откл", "Off");
			}
		}
		if (Field == EExoVehicleField::TrackSteerMode)
		{
			switch (Value)
			{
			case 0: return EXOLOC("Дифференциал", "Differential");
			case 1: return EXOLOC("Разворот", "Pivot");
			case 2: return EXOLOC("Инверт.", "Inverted");
			default: return EXOLOC("Фиксир.", "Fixed");
			}
		}
		switch (Value)
		{
		case 0: return EXOLOC("Авто", "Auto");
		case 1: return EXOLOC("Рулевое", "Steer");
		case 2: return EXOLOC("Фиксир.", "Fixed");
		default: return EXOLOC("Инверт.", "Inverted");
		}
	}

	struct FMoveUnitRowVis
	{
		FBPRect Rect;
		int32 Block = INDEX_NONE;
		int32 UnitIdx = 0;
	};

	struct FMoveSliderVis
	{
		FBPRect Row;     // full pressable row band (LMB anywhere on the row drags the slider)
		FBPRect Track;   // visual track bar (cursor X is mapped to Track.X .. Track.R())
		FBPRect Minus;   // − stepper
		FBPRect Plus;    // + stepper
		int32 Block = INDEX_NONE;
		EExoVehicleField Field = EExoVehicleField::Stiffness;
		float Min = 0.f, Max = 1.f, Step = 0.05f;
	};

	struct FMoveChipVis
	{
		FBPRect Rect;
		int32 Block = INDEX_NONE;
		EExoVehicleField Field = EExoVehicleField::DriveMode;
		int32 Value = 0;
	};

	struct FBPLayout
	{
		float S = 1.f;
		FVector2D Size = FVector2D::ZeroVector;
		FBPRect Panel;
		FBPRect CloseBtn;
		FVector2D HeaderIcon = FVector2D::ZeroVector;
		FBPRect PowerPill;
		FBPRect TabRect[5];
		// sidebar
		FBPRect Sidebar;
		FBPRect SideList;
		float SideHeaderH = 36.f;
		float SideFuncH = 56.f, SideFuncStride = 60.f;
		float SideGroupH = 36.f, SideGroupStride = 40.f, SideGroupTitleH = 26.f;
		float SideMaxScroll = 0.f, SideScroll = 0.f;
		// content
		FBPRect Content;
		int32 Tab = 0;
		// overview
		FBPRect Card[5];
		float CardH1 = 148.f, CardH2 = 122.f;
		// Stage 5.4 pilot seat mode: «Динамика и плавучесть» card block above the summary cards on the Overview tab
		bool bPilot = false;
		FBPRect DynCard;
		FBPRect RespawnPanel;
		FBPRect RespawnBtn;
		FBPRect InfoPanel;
		// craft
		FBPRect MachineCard;
		FBPRect MachineView;
		float MachineRowH = 46.f, MachineRowStride = 50.f, MachineMaxScroll = 0.f, MachineScroll = 0.f;
		FBPRect RecipeCard;
		FBPRect RecipeView;
		float CraftHeaderH = 28.f, CraftRowH = 64.f, CraftRowStride = 70.f, CraftMaxScroll = 0.f, CraftScroll = 0.f;
		// inventory
		FBPRect MachineStrip;
		int32 MachineStripBlock = INDEX_NONE;
		FBPRect CardA, CardB, CardC;
		FBPRect SwapBtn;
		FVector2D PlayerGridOrigin = FVector2D::ZeroVector;
		FVector2D HotbarOrigin = FVector2D::ZeroVector;
		float StorageCell = 45.f, StorageGap = 4.f, PlayerCell = 36.f, PlayerGap = 3.f;
		// access
		FBPRect AccessCard;
		FBPRect ModeBtns[3];
		FBPRect AccessRefreshBtn;
		float AccessHintY = 0.f, AccessColCaptionsY = 0.f;
		FBPRect PlayerListView;
		float PlayerRowH = 54.f, PlayerRowStride = 60.f, PlayerMaxScroll = 0.f, PlayerScroll = 0.f;
		// Stage 5.6 movement tab (vehicle units + selected unit settings)
		FBPRect MoveSum;
		FBPRect MoveListCard;
		FBPRect MoveListView;
		FBPRect MoveSetCard;
		FBPRect MoveSetView; // clipped settings area between the header and the note
		float MoveRowH = 58.f, MoveRowStride = 62.f, MoveMaxScroll = 0.f, MoveScroll = 0.f;
		float MoveNoteTop = 0.f, MovePilotHintY = 0.f;
		int32 MoveSelBlock = INDEX_NONE;
		bool bMoveHasUnits = false;
		TArray<int32> MoveUnits;
		TArray<FMoveUnitRowVis> MoveRows;
		TArray<FMoveSliderVis> MoveSliders;
		TArray<FMoveChipVis> MoveChips;
		// footer
		float FooterSepY = 0.f, FooterCY = 0.f;
		// caches
		FExoBaseSummary Summary;
		bool bIsOwner = false;
		bool bCanUse = false;
		bool bCanBuild = false;
		TArray<int32> SideFuncRows;
		TArray<FSideGroup> SideGroups;
		TArray<FStorageRef> Storages;
		TMap<FName, int32> BaseItemCounts;
		TMap<FName, int32> RecipeQueueCounts;
		TArray<int32> Assemblers;
		int32 NumRegularAsm = 0, NumAdvancedAsm = 0;
		int32 TotalStorageSlots = 0, UsedStorageSlots = 0;
		TArray<const FExoMachineRecipe*> Recipes;
		TArray<FCraftRowItem> CraftRows;
		TArray<FAccessRow> AccessRows;
		int32 SelA = INDEX_NONE, SelAInv = 0, SelB = INDEX_NONE, SelBInv = 0;
		TArray<PBPSlotVis> Slots;
		TArray<FRecipeBtnVis> RecipeBtns;
		TArray<FAccessChipVis> AccessChips;
	};

	// ====================================================================================================================
	// SExoBasePanel
	// ====================================================================================================================
	class SExoBasePanel : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SExoBasePanel) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, UExoUISubsystem* InUI)
		{
			UI = InUI;
			SetCanTick(true);
		}

		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(1920.0, 1080.0); }
		virtual bool SupportsKeyboardFocus() const override { return true; }

		// ------------------------------------------------------------------------------------------------------------
		// Tick: live data → auto-close on invalid structure, repaint every frame
		// ------------------------------------------------------------------------------------------------------------
		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
		{
			UExoUISubsystem* U = UI.Get();
			if (!U || !IsPanelOpen())
			{
				bWasOpen = false;
				return;
			}
			UExoConstructionSubsystem* Con = GetCon();
			TSharedPtr<FExoStructure> S = Con ? Con->FindStructure(PanelStructureId()) : nullptr;
			if (!S.IsValid())
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: base/pilot panel auto-closed (structure %d no longer exists)."), PanelStructureId());
				ResetDrag();
				ClosePanel();
				return;
			}
			if (!bWasOpen)
			{
				bWasOpen = true;
				SideScroll = 0.f;
				MachineScroll = 0.f;
				CraftScroll = 0.f;
				PlayerScroll = 0.f;
				MoveScroll = 0.f;
				MoveSelBlock = INDEX_NONE;
				CancelMoveDrag();
				LastAccessRefresh = -100.0;
			}
			// Stage 5.6 Movement tab: trailing flush of the throttled slider drag + cancel when another tab is active.
			if (U->GetBasePanelTab() != 4)
			{
				CancelMoveDrag();
			}
			else
			{
				TickMoveDrag();
			}
			// Access tab: refresh the player list once on tab entry (throttled) so a panel opened on Обзор still shows fresh data.
			if (U->GetBasePanelTab() == 3 && LastAccessTab != 3 && FPlatformTime::Seconds() - LastAccessRefresh > 1.0)
			{
				LastAccessRefresh = FPlatformTime::Seconds();
				RequestPlayerList();
			}
			LastAccessTab = U->GetBasePanelTab();
			Invalidate(EInvalidateWidgetReason::Paint);
		}

		// ------------------------------------------------------------------------------------------------------------
		// OnPaint
		// ------------------------------------------------------------------------------------------------------------
		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
			UExoUISubsystem* U = UI.Get();
			if (!U || !IsPanelOpen() || LocalSize.X < 8.f || LocalSize.Y < 8.f)
			{
				return LayerId;
			}
			UExoConstructionSubsystem* Con = GetCon();
			TSharedPtr<FExoStructure> Struct = Con ? Con->FindStructure(PanelStructureId()) : nullptr;
			if (!Struct.IsValid())
			{
				return LayerId;
			}
			ExoBlocks::EnsureInit();
			ExoItems::EnsureInit();
			ExoIndustry::EnsureInit();

			ComputeLayout(LocalSize);
			const FBPLayout& L = Layout;
			const float S = L.S;
			const int32 L0 = LayerId;
			const FLinearColor TextMain = ExoUI::ColText;

			// ---- window -------------------------------------------------------------------------------------------
			ExoUI::DrawShadow(OutDrawElements, L0, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 18.f * S, 24.f * S, 0.46f);
			ExoUI::DrawRounded(OutDrawElements, L0 + 1, AllottedGeometry, FVector2D(L.Panel.X, L.Panel.Y), FVector2D(L.Panel.W, L.Panel.H), 18.f * S,
				FLinearColor(0.046f, 0.052f, 0.062f, 0.94f), ExoUI::ColBorderHi, 1.f * S);
			ExoUI::DrawGradient(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.Panel.X + 22.f * S, L.Panel.Y + 1.f * S), FVector2D(L.Panel.W - 44.f * S, 2.f * S),
				WithA(ExoUI::ColAccent, 0.55f), WithA(ExoUI::ColAccent, 0.0f), false);

			// ---- header -------------------------------------------------------------------------------------------
			ExoUI::DrawRounded(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.HeaderIcon.X - 19.f * S, L.HeaderIcon.Y - 19.f * S), FVector2D(38.f * S, 38.f * S), 10.f * S, FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), ExoUI::ColAccentLine, 1.f * S);
			const bool bPilotHeader = IsPilotMode();
			if (bPilotHeader)
			{
				// Pilot seat mode: seat glyph in the header tile (orange) instead of the gear.
				ExoUI::DrawIcon(OutDrawElements, L0 + 3, AllottedGeometry, L.HeaderIcon, 25.f * S, FName(TEXT("block_pilot_seat")), ExoUI::ColAccent, 1.9f * S);
			}
			else
			{
				ExoUI::DrawIcon(OutDrawElements, L0 + 3, AllottedGeometry, L.HeaderIcon, 24.f * S, FName(TEXT("gear")), ExoUI::ColAccent, 2.0f * S);
			}
			const float HeaderCY = L.HeaderIcon.Y;
			const float TitleX = L.HeaderIcon.X + 30.f * S;
			const FString Title = bPilotHeader ? EXOLOC("Кресло пилота", "Pilot Seat") : EXOLOC("Панель управления базой", "Base Control Panel");
			float TitleW = 0.f;
			if (bPilotHeader)
			{
				TitleW = DrawTextC(OutDrawElements, L0 + 3, AllottedGeometry, TitleX, HeaderCY - 8.f * S, Title, 19.f * S, TextMain, true);
				DrawTextC(OutDrawElements, L0 + 3, AllottedGeometry, TitleX + 1.f * S, HeaderCY + 12.f * S, EXOLOC("Панель управления подвижной базой", "Mobile base control panel"), 10.f * S, ExoUI::ColAccentHi, false);
			}
			else
			{
				TitleW = DrawTextC(OutDrawElements, L0 + 3, AllottedGeometry, TitleX, HeaderCY, Title, 20.f * S, TextMain, true);
			}
			// structure id + owner badge
			{
				float BX = TitleX + TitleW + 16.f * S;
				const FString StructTxt = FString::Printf(TEXT("%s #%d"), *EXOLOC("Постройка", "Structure"), Struct->Id);
				const float SW = DrawTextC(OutDrawElements, L0 + 3, AllottedGeometry, BX, HeaderCY + 0.5f * S, StructTxt, 12.5f * S, ExoUI::ColTextDim, true);
				BX += SW + 10.f * S;
				FString OwnerTxt;
				if (L.bIsOwner)
				{
					OwnerTxt = EXOLOC("Вы — владелец", "You own this base");
				}
				else
				{
					OwnerTxt = FString::Printf(TEXT("%s: %s"), *EXOLOC("Владелец", "Owner"), *PlayerLabel(L.Summary.OwnerPlayerId));
				}
				const float OW = static_cast<float>(ExoUI::MeasureText(OwnerTxt, 11.f * S, true).X) + 26.f * S;
				const float MaxBX = L.PowerPill.X - 10.f * S;
				if (BX + OW <= MaxBX)
				{
					ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(BX, HeaderCY - 11.f * S), FVector2D(OW, 22.f * S), 11.f * S,
						L.bIsOwner ? ExoUI::ColAccentSoft : FLinearColor(1.f, 1.f, 1.f, 0.06f), L.bIsOwner ? ExoUI::ColAccentLine : ExoUI::ColBorder, 1.f * S);
					DrawTextC(OutDrawElements, L0 + 4, AllottedGeometry, BX + OW * 0.5f, HeaderCY, OwnerTxt, 11.f * S, L.bIsOwner ? ExoUI::ColAccentHi : ExoUI::ColTextDim, true, 0.5f);
				}
			}
			// power balance pill
			{
				const FLinearColor BalCol = Struct->BalanceW < -0.5f ? ExoUI::ColRed : (Struct->BalanceW > 0.5f ? ExoUI::ColGreen : ExoUI::ColTextDim);
				const FString BalTxt = FString::Printf(TEXT("%s: %s"), *EXOLOC("Баланс сети", "Grid balance"), *SignedW(Struct->BalanceW));
				const float TW = static_cast<float>(ExoUI::MeasureText(BalTxt, 11.5f * S, true).X);
				const float PW = TW + 40.f * S;
				const float PX = L.CloseBtn.X - 40.f * S - PW;
				ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(PX, HeaderCY - 14.f * S), FVector2D(PW, 28.f * S), 14.f * S, FLinearColor(0.075f, 0.085f, 0.102f, 0.92f), WithA(BalCol, 0.45f), 1.f * S);
				ExoUI::DrawCircle(OutDrawElements, L0 + 4, AllottedGeometry, FVector2D(PX + 15.f * S, HeaderCY), 4.f * S, BalCol);
				DrawTextC(OutDrawElements, L0 + 4, AllottedGeometry, PX + 26.f * S, HeaderCY, BalTxt, 11.5f * S, BalCol, true);
				// "Esc" key hint left of the close button
				DrawKeyHint(OutDrawElements, L0 + 3, AllottedGeometry, PX - 8.f * S - 52.f * S, HeaderCY, TEXT("Esc"), FString(), 0.f);
			}
			{
				const bool bCloseHover = bMouseInside && L.CloseBtn.Contains(LastMousePos);
				ExoUI::DrawRounded(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(L.CloseBtn.X, L.CloseBtn.Y), FVector2D(L.CloseBtn.W, L.CloseBtn.H), 8.f * S,
					bCloseHover ? FLinearColor(0.93f, 0.27f, 0.27f, 0.25f) : ExoUI::ColSlot, bCloseHover ? ExoUI::ColRed : ExoUI::ColBorder, 1.f * S);
				ExoUI::DrawIcon(OutDrawElements, L0 + 4, AllottedGeometry, L.CloseBtn.Center(), 14.f * S, FName(TEXT("close")), bCloseHover ? FLinearColor(1.f, 0.8f, 0.78f, 1.f) : ExoUI::ColTextDim, 1.9f * S);
			}

			// ---- top mode switch tabs -----------------------------------------------------------------------------
			{
				struct FTabDef { const TCHAR* Ru; const TCHAR* En; const TCHAR* Icon; };
				const FTabDef Tabs[5] = {
					{ TEXT("Обзор"), TEXT("Overview"), TEXT("grid") },
					{ TEXT("Крафт компонентов"), TEXT("Component crafting"), TEXT("craft") },
					{ TEXT("Инвентари"), TEXT("Inventories"), TEXT("bag") },
					{ TEXT("Доступ"), TEXT("Access"), TEXT("user") },
					{ TEXT("Движение"), TEXT("Movement"), TEXT("vehicle") },
				};
				for (int32 i = 0; i < 5; ++i)
				{
					const FBPRect& R = L.TabRect[i];
					const bool bActive = (L.Tab == i);
					const bool bHover = bMouseInside && R.Contains(LastMousePos);
					const float Rad = 10.f * S;
					if (bActive)
					{
						ExoUI::DrawShadow(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), Rad, 6.f * S, 0.28f);
						ExoUI::DrawRounded(OutDrawElements, L0 + 4, AllottedGeometry, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), Rad, ExoUI::ColAccent, ExoUI::ColAccentHi, 1.2f * S);
					}
					else
					{
						ExoUI::DrawRounded(OutDrawElements, L0 + 4, AllottedGeometry, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), Rad,
							bHover ? ExoUI::ColSlotHi : FLinearColor(0.085f, 0.093f, 0.110f, 0.90f), bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * S);
					}
					const FLinearColor TxtCol = bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (bHover ? ExoUI::ColText : ExoUI::ColTextDim);
					const FString Lbl = ExoLoc::Tr(Tabs[i].Ru, Tabs[i].En);
					const float FontPx = (i < 2 ? 14.5f : 13.f) * S;
					const bool bBold = true;
					const float TxtW = static_cast<float>(ExoUI::MeasureText(Lbl, FontPx, bBold).X);
					const float IconSz = 19.f * S;
					const float GroupW = IconSz + 8.f * S + TxtW;
					const float GX = R.X + (R.W - GroupW) * 0.5f;
					const float CY = R.Y + R.H * 0.5f;
					ExoUI::DrawIcon(OutDrawElements, L0 + 5, AllottedGeometry, FVector2D(GX + IconSz * 0.5f, CY), IconSz, FName(Tabs[i].Icon), TxtCol, 1.8f * S);
					DrawTextC(OutDrawElements, L0 + 5, AllottedGeometry, GX + IconSz + 8.f * S, CY, Lbl, FontPx, TxtCol, bBold);
				}
				// subtle separator between the two mode switches and the secondary tabs
				const FBPRect& R2 = L.TabRect[1];
				const FBPRect& R3 = L.TabRect[2];
				if (R3.X - R2.R() > 14.f * S)
				{
					ExoUI::DrawRect(OutDrawElements, L0 + 3, AllottedGeometry, FVector2D(R2.R() + (R3.X - R2.R()) * 0.5f, R2.Y + 9.f * S), FVector2D(1.f * S, R2.H - 18.f * S), ExoUI::ColBorder);
				}
			}

			// ---- sidebar (all tabs) -------------------------------------------------------------------------------
			PaintSidebar(OutDrawElements, L0 + 5, AllottedGeometry, *Struct);

			// ---- tab content --------------------------------------------------------------------------------------
			switch (L.Tab)
			{
			case 1:  PaintCraft(OutDrawElements, L0 + 5, AllottedGeometry, *Struct); break;
			case 2:  PaintInventory(OutDrawElements, L0 + 5, AllottedGeometry, *Struct); break;
			case 3:  PaintAccess(OutDrawElements, L0 + 5, AllottedGeometry, *Struct); break;
			case 4:  PaintMovement(OutDrawElements, L0 + 5, AllottedGeometry, *Struct); break;
			case 0:
			default: PaintOverview(OutDrawElements, L0 + 5, AllottedGeometry, *Struct); break;
			}

			// ---- footer hints -------------------------------------------------------------------------------------
			{
				ExoUI::DrawRect(OutDrawElements, L0 + 2, AllottedGeometry, FVector2D(L.Panel.X + 18.f * S, L.FooterSepY), FVector2D(L.Panel.W - 36.f * S, 1.f * S), ExoUI::ColBorder);
				struct FHint { FString Key; FString Desc; };
				const FHint Hints[5] = {
					{ TEXT("Esc"), EXOLOC("Закрыть", "Close") },
					{ EXOLOC("ЛКМ", "LMB"), EXOLOC("Выбрать", "Select") },
					{ EXOLOC("Shift+ЛКМ", "Shift+LMB"), EXOLOC("Цель B / ×10", "Target B / ×10") },
					{ EXOLOC("Ctrl+ЛКМ", "Ctrl+LMB"), EXOLOC("Разделить", "Split") },
					{ EXOLOC("Колесо", "Wheel"), EXOLOC("Прокрутка", "Scroll") },
				};
				float X = L.Panel.X + 22.f * S;
				for (const FHint& H : Hints)
				{
					const float EndX = DrawKeyHint(OutDrawElements, L0 + 6, AllottedGeometry, X, L.FooterCY, H.Key, H.Desc, 11.f * S);
					X = EndX + 14.f * S;
				}
				const FString RightTxt = L.Tab == 2
					? EXOLOC("A ↔ B: перетаскивание между хранилищами базы", "A ↔ B: drag between base storages")
					: (L.Tab == 1 ? EXOLOC("Очередь: − / + (Shift или Ctrl — по 10)", "Queue: − / + (Shift or Ctrl — 10 at once)")
						: (L.Tab == 4 ? EXOLOC("Движители: выберите строку слева · ползунок тянется ЛКМ · − / + шаг", "Units: pick a row on the left · drag sliders with LMB · − / + step") : FString()));
				if (!RightTxt.IsEmpty())
				{
					DrawTextC(OutDrawElements, L0 + 6, AllottedGeometry, L.Panel.R() - 22.f * S, L.FooterCY, ExoUI::Ellipsize(RightTxt, 11.f * S, false, 420.f * S), 11.f * S, ExoUI::ColTextFaint, false, 1.0f);
				}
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
			const FBPLayout& L = Layout;
			const float S = L.S;
			const bool bRight = MouseEvent.GetEffectingButton() == EKeys::RightMouseButton;
			if (bRight)
			{
				// Right click on a sidebar storage block = choose it as target storage B (like Shift+click).
				if (L.SideList.Contains(LastMousePos))
				{
					const int32 Row = SideFuncRowAt(LastMousePos);
					if (Row != INDEX_NONE && L.SideFuncRows.IsValidIndex(Row))
					{
						if (U->SelectBasePanelBlock(L.SideFuncRows[Row], true))
						{
							U->SetBasePanelTab(2);
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: base panel target B <- block %d."), L.SideFuncRows[Row]);
						}
					}
					return FocusReply();
				}
				return FReply::Unhandled();
			}
			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return FReply::Unhandled();
			}

			if (!L.Panel.Contains(LastMousePos))
			{
				ClosePanel(); // click outside closes the panel (same as Esc)
				return FReply::Handled();
			}
			if (L.CloseBtn.Contains(LastMousePos))
			{
				ClosePanel();
				return FReply::Handled();
			}

			// tabs
			for (int32 i = 0; i < 5; ++i)
			{
				if (L.TabRect[i].Contains(LastMousePos))
				{
					if (U->GetBasePanelTab() != i)
					{
						ResetDrag();
						CancelMoveDrag();
						U->SetBasePanelTab(i);
						if (i == 3)
						{
							RequestPlayerList();
							LastAccessRefresh = FPlatformTime::Seconds();
						}
					}
					return FocusReply();
				}
			}

			// sidebar
			if (L.SideList.Contains(LastMousePos))
			{
				const int32 Row = SideFuncRowAt(LastMousePos);
				if (Row != INDEX_NONE && L.SideFuncRows.IsValidIndex(Row))
				{
					const int32 BlockIdx = L.SideFuncRows[Row];
					ResetDrag();
					if (U->SelectBasePanelBlock(BlockIdx, MouseEvent.IsShiftDown()))
					{
						U->SetBasePanelTab(2);
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI: base panel side click block=%d -> selA=%d:%d selB=%d:%d."),
							BlockIdx, U->GetBasePanelSelA(), U->GetBasePanelSelAInv(), U->GetBasePanelSelB(), U->GetBasePanelSelBInv());
					}
					return FocusReply();
				}
				return FocusReply();
			}

			// ---- tab-specific clicks ----
			const int32 Sid = PanelStructureId();
			if (L.Tab == 0)
			{
				if (L.RespawnBtn.Contains(LastMousePos))
				{
					if (!L.bCanUse)
					{
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetRespawnPoint skipped (no use access to structure %d)."), Sid);
					}
					else
					{
						const int32 Add = L.Summary.bHasRespawnPoint ? 0 : 1;
						SendReq((uint8)EExoConRequestType::SetRespawnPoint, Sid, Add);
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetRespawnPoint request struct=%d flag=%d."), Sid, Add);
					}
					return FocusReply();
				}
			}
			else if (L.Tab == 1)
			{
				for (const FRecipeBtnVis& Btn : L.RecipeBtns)
				{
					if (Btn.Rect.Contains(LastMousePos) && L.Recipes.IsValidIndex(Btn.RecipeIndex))
					{
						const FExoMachineRecipe* R = L.Recipes[Btn.RecipeIndex];
						if (R && IsRecipeCapable(*R))
						{
							const bool bTen = MouseEvent.IsShiftDown() || MouseEvent.IsControlDown();
							const int32 Delta = Btn.Delta * (bTen ? 10 : 1);
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: AdjustQueue request struct=%d auto block=-1 recipe=%s delta=%d (queue before=%d)."),
								Sid, *R->Id.ToString(), Delta, QueueCountForRecipe(*R));
							SendAdjustQueue(R->Id, Delta);
						}
						else
						{
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: AdjustQueue ignored (no capable assembler for %s)."), R ? *R->Id.ToString() : TEXT("?"));
						}
						return FocusReply();
					}
				}
			}
			else if (L.Tab == 2)
			{
				if (L.SwapBtn.Contains(LastMousePos) && L.SelB != INDEX_NONE)
				{
					U->SetBasePanelSelection(L.SelB, L.SelBInv, L.SelA, L.SelAInv);
					UE_LOG(LogExoWorld, Log, TEXT("ExoUI: base panel swap A/B -> selA=%d:%d selB=%d:%d."), L.SelB, L.SelBInv, L.SelA, L.SelAInv);
					ResetDrag();
					return FocusReply();
				}
				const int32 SlotIdx = HitSlot(LastMousePos);
				if (SlotIdx != INDEX_NONE)
				{
					SelectedSlotIdx = SlotIdx;
					const PBPSlotVis& V = L.Slots[SlotIdx];
					const FExoItemStack St = GetSlotStack(V);
					if (!St.IsEmpty() && V.Slot >= 0)
					{
						DragKind = V.Kind;
						DragBlock = V.Block;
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
			}
			else if (L.Tab == 3)
			{
				if (L.AccessRefreshBtn.Contains(LastMousePos))
				{
					RequestPlayerList();
					LastAccessRefresh = FPlatformTime::Seconds();
					return FocusReply();
				}
				for (int32 i = 0; i < 3; ++i)
				{
					if (L.ModeBtns[i].Contains(LastMousePos))
					{
						if (L.bIsOwner)
						{
							SendReq((uint8)EExoConRequestType::SetAccess, Sid, 0, i);
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetAccess request struct=%d mode=%d."), Sid, i);
						}
						return FocusReply();
					}
				}
				for (const FAccessChipVis& Chip : L.AccessChips)
				{
					if (Chip.Rect.Contains(LastMousePos))
					{
						if (!L.bIsOwner)
						{
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetPlayerAccess ignored (local player is not the owner of structure %d)."), Sid);
							return FocusReply();
						}
						if (Chip.Bit == 2)
						{
							SendReq((uint8)EExoConRequestType::SetPlayerAccess, Sid, Chip.PlayerId, 0, 0);
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetPlayerAccess request struct=%d player=%d flags=0 allow=0 (revoke offline)."), Sid, Chip.PlayerId);
							return FocusReply();
						}
						// Toggle exactly the clicked right. Server contract (ExoBase::ApplySetPlayerAccess): C = bit mask of the
						// rights to change (bit0 = use, bit1 = build/destroy ±50 m), D = 1 grants exactly those bits and D = 0
						// revokes exactly those bits (C = 0, D = 0 revokes everything). The server never applies the un-flagged
						// bits, so each chip sends only its own bit.
						const bool bWasGranted = (Chip.Bit == 1) ? L.Summary.AllowedBuildPlayers.Contains(Chip.PlayerId) : L.Summary.AllowedUsePlayers.Contains(Chip.PlayerId);
						const int32 Bit = Chip.Bit == 1 ? 2 : 1;
						const int32 Allow = bWasGranted ? 0 : 1;
						SendReq((uint8)EExoConRequestType::SetPlayerAccess, Sid, Chip.PlayerId, Bit, Allow);
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetPlayerAccess request struct=%d player=%d flags=%d allow=%d (%s)."), Sid, Chip.PlayerId, Bit, Allow, bWasGranted ? TEXT("revoke") : TEXT("grant"));
						return FocusReply();
					}
				}
			}
			else if (L.Tab == 4)
			{
				// Stage 5.6 Movement tab: unit rows, chips, steppers and slider rows (LMB press on a row starts the drag).
				if (!L.bMoveHasUnits)
				{
					return FocusReply();
				}
				for (const FMoveUnitRowVis& Row : L.MoveRows)
				{
					if (Row.Rect.Contains(LastMousePos))
					{
						CancelMoveDrag();
						if (MoveSelBlock != Row.Block)
						{
							MoveSelBlock = Row.Block;
							UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement tab selected unit block=%d (#%d)."), Row.Block, Row.UnitIdx + 1);
						}
						return FocusReply();
					}
				}
				// discrete chips (DriveMode / SteerMode) — sent instantly
				for (const FMoveChipVis& Chip : L.MoveChips)
				{
					if (Chip.Rect.Contains(LastMousePos))
					{
						SendVehicleValue(Chip.Block, Chip.Field, static_cast<float>(Chip.Value), false);
						return FocusReply();
					}
				}
				// stepper buttons − / + — sent instantly (one grid step per click)
				for (const FMoveSliderVis& Sl : L.MoveSliders)
				{
					const bool bMinus = Sl.Minus.Contains(LastMousePos);
					const bool bPlus = Sl.Plus.Contains(LastMousePos);
					if (bMinus || bPlus)
					{
						const int32 Cur = GetLiveFieldValue(Sl.Block, Sl.Field);
						const float NewVal = VehSnapValue(Sl.Field, Cur + (bPlus ? Sl.Step : -Sl.Step));
						SendVehicleValue(Sl.Block, Sl.Field, NewVal, false);
						return FocusReply();
					}
				}
				// continuous slider rows — press anywhere on the row band and drag
				for (const FMoveSliderVis& Sl : L.MoveSliders)
				{
					if (Sl.Row.Contains(LastMousePos))
					{
						BeginMoveDrag(Sl);
						ApplyMoveDragAt(LastMousePos, false);
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement slider drag start struct=%d block=%d field=%d value=%.3f."), Sid, Sl.Block, (int32)Sl.Field, MoveDragValue);
						return FocusReply().CaptureMouse(SharedThis(this));
					}
				}
			}
			return FocusReply();
		}

		virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			// Route rapid second clicks through the normal handler so «+»/«−»/chips register every click.
			if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton || MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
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
			if (bMoveDragActive)
			{
				// final flush of the dragged slider value before releasing the mouse capture
				ApplyMoveDragAt(LastMousePos, false);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement slider drag end block=%d field=%d value=%.3f."), MoveDragBlock, (int32)MoveDragField, MoveDragValue);
				CancelMoveDrag();
				return FReply::Handled().ReleaseMouseCapture();
			}
			if (bDragCandidate || bDragging)
			{
				if (bDragging)
				{
					HandleDrop(LastMousePos);
				}
				bDragCandidate = false;
				bDragging = false;
				DragKind = 0;
				DragBlock = INDEX_NONE;
				DragInv = 0;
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
			if (bMoveDragActive)
			{
				// keep tracking while the mouse is held (even outside the bar vertically): value comes from the cursor X only
				ApplyMoveDragAt(LastMousePos, true);
				return FReply::Handled();
			}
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
			if (!U || !IsPanelOpen())
			{
				return FReply::Unhandled();
			}
			const FVector2D P = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			LastMousePos = P;
			bMouseInside = true;
			ComputeLayout(MyGeometry.GetLocalSize());
			const FBPLayout& L = Layout;
			const float Wheel = MouseEvent.GetWheelDelta();
			if (FMath::Abs(Wheel) < 0.001f || !L.Panel.Contains(P))
			{
				return FReply::Handled();
			}
			if (L.SideList.Contains(P) && L.SideMaxScroll > 0.f)
			{
				SideScroll = FMath::Clamp(SideScroll - Wheel * (L.SideFuncStride * 1.5f), 0.f, L.SideMaxScroll);
				return FReply::Handled();
			}
			if (L.Tab == 1)
			{
				if (L.MachineView.Contains(P) && L.MachineMaxScroll > 0.f)
				{
					MachineScroll = FMath::Clamp(MachineScroll - Wheel * L.MachineRowStride, 0.f, L.MachineMaxScroll);
					return FReply::Handled();
				}
				if (L.RecipeView.Contains(P) && L.CraftMaxScroll > 0.f)
				{
					CraftScroll = FMath::Clamp(CraftScroll - Wheel * (L.CraftRowStride * 1.5f), 0.f, L.CraftMaxScroll);
					return FReply::Handled();
				}
			}
			else if (L.Tab == 3)
			{
				if (L.PlayerListView.Contains(P) && L.PlayerMaxScroll > 0.f)
				{
					PlayerScroll = FMath::Clamp(PlayerScroll - Wheel * L.PlayerRowStride, 0.f, L.PlayerMaxScroll);
					return FReply::Handled();
				}
			}
			else if (L.Tab == 4)
			{
				if (L.MoveListView.Contains(P) && L.MoveMaxScroll > 0.f)
				{
					MoveScroll = FMath::Clamp(MoveScroll - Wheel * (L.MoveRowStride * 1.5f), 0.f, L.MoveMaxScroll);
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
			const FKey Key = InKeyEvent.GetKey();
			if (Key == EKeys::Escape)
			{
				ResetDrag();
				U->OnEscape(); // Escape priority lives in the subsystem: base panel closes first
				return FReply::Handled();
			}
			// Tab switching with 1..4 / Q/E is a small convenience (ignored while a text field would be active — none here).
			if (Key == EKeys::One) { ResetDrag(); CancelMoveDrag(); U->SetBasePanelTab(0); return FReply::Handled(); }
			if (Key == EKeys::Two) { ResetDrag(); CancelMoveDrag(); U->SetBasePanelTab(1); return FReply::Handled(); }
			if (Key == EKeys::Three) { ResetDrag(); CancelMoveDrag(); U->SetBasePanelTab(2); return FReply::Handled(); }
			if (Key == EKeys::Four) { ResetDrag(); CancelMoveDrag(); U->SetBasePanelTab(3); RequestPlayerList(); return FReply::Handled(); }
			if (Key == EKeys::Five) { ResetDrag(); CancelMoveDrag(); U->SetBasePanelTab(4); return FReply::Handled(); }
			// I / B / F and every other gameplay key: the subsystem ignores them while the panel is open.
			return FReply::Unhandled();
		}

	private:
		// ------------------------------------------------------------------------------------------------------------
		// Shared base / pilot seat panel state (this widget serves both modals; pilot mode = pilot seat panel open).
		// ------------------------------------------------------------------------------------------------------------
		bool IsPanelOpen() const
		{
			const UExoUISubsystem* U = UI.Get();
			return U && (U->IsBasePanelOpen() || U->IsPilotPanelOpen());
		}

		bool IsPilotMode() const
		{
			const UExoUISubsystem* U = UI.Get();
			return U && U->IsPilotPanelOpen();
		}

		int32 PanelStructureId() const
		{
			const UExoUISubsystem* U = UI.Get();
			return U ? U->GetActivePanelStructureId() : 0;
		}

		void ClosePanel() const
		{
			UExoUISubsystem* U = UI.Get();
			if (!U)
			{
				return;
			}
			if (U->IsPilotPanelOpen())
			{
				U->ClosePilotPanel();
			}
			else
			{
				U->CloseBasePanel();
			}
		}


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

		int32 GetLocalPlayerId() const
		{
			const AExoPlayerController* PC = GetPC();
			const UExoProfileComponent* Profile = PC ? PC->GetProfile() : nullptr;
			return Profile ? Profile->GetUniquePlayerId() : 0;
		}

		FReply FocusReply()
		{
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse, true);
		}

		void ResetDrag()
		{
			bDragCandidate = false;
			bDragging = false;
			DragKind = 0;
			DragBlock = INDEX_NONE;
			DragInv = 0;
			DragSlot = -1;
			DragItem = NAME_None;
			DragCount = 0;
			DragSplit = false;
		}

		void RequestPlayerList() const
		{
			UExoUISubsystem* U = UI.Get();
			AExoPlayerController* PC = GetPC();
			UExoConstructionSubsystem* Con = GetCon();
			if (!U || !PC)
			{
				return;
			}
			if (PC->IsLocalController())
			{
				PC->Server_RequestPlayerList();
				if (Con && U->GetWorld() && U->GetWorld()->GetNetMode() == NM_Client)
				{
					PC->Server_ConSyncRequest();
				}
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: player list requested for base panel (structure=%d)."), PanelStructureId());
			}
		}

		FString PlayerLabel(int32 PlayerId) const
		{
			const UExoUISubsystem* U = UI.Get();
			if (U)
			{
				for (const FExoPlayerInfo& PInfo : U->GetPlayerList())
				{
					if (PInfo.PlayerId == PlayerId && !PInfo.Name.IsEmpty())
					{
						return PInfo.Name;
					}
				}
			}
			return FString::Printf(TEXT("%s #%d"), *EXOLOC("Игрок", "Player"), PlayerId);
		}

		void SendReq(uint8 Type, int32 A, int32 B, int32 C = 0, int32 D = 0, int32 E = 0, int32 F = 0, int32 G = 0, FName Key = NAME_None, float FloatA = 0.f)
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
			Req.FloatA = FloatA;
			Con->SendRequest(PC, Req);
		}

		/** Sends AdjustQueue with the delta in C (contract: A=StructureId, B=-1 auto, Key=RecipeId, C=delta). */
		void SendAdjustQueue(FName RecipeId, int32 Delta)
		{
			AExoPlayerController* PC = GetPC();
			UExoConstructionSubsystem* Con = GetCon();
			const UExoUISubsystem* U = UI.Get();
			if (!PC || !Con || !U)
			{
				return;
			}
			FExoConRequest Req;
			Req.Type = (uint8)EExoConRequestType::AdjustQueue;
			Req.A = PanelStructureId();
			Req.B = -1;
			Req.C = Delta;
			Req.Key = RecipeId;
			Con->SendRequest(PC, Req);
		}

		// ------------------------------------------------------------------------------------------------------------
		// Stage 5.6 Movement tab: selected unit settings (live read-back + throttled SetVehicleSettings requests)
		// ------------------------------------------------------------------------------------------------------------
		/** Live value of a field on a block in the client-synced structure snapshot (0 when the block is gone). */
		float GetLiveFieldValue(int32 BlockIdx, EExoVehicleField Field) const
		{
			UExoConstructionSubsystem* Con = GetCon();
			TSharedPtr<FExoStructure> S = Con ? Con->FindStructure(PanelStructureId()) : nullptr;
			if (S.IsValid() && S->Blocks.IsValidIndex(BlockIdx))
			{
				return S->Blocks[BlockIdx].Vehicle.Get(Field);
			}
			return 0.f;
		}

		/**
		 * Sends SetVehicleSettings {A=StructureId, B=BlockIndex, C=Field, FloatA=Value} unless the same value was already
		 * requested for this block+field (duplicate suppression, epsilon 0.004). With bThrottle = true (slider drags) the
		 * request rate is limited to ~10 Hz; the newest skipped value is kept as pending and flushed by TickMoveDrag()
		 * (mouse held still) or on mouse-up.
		 */
		void SendVehicleValue(int32 BlockIdx, EExoVehicleField Field, float Value, bool bThrottle)
		{
			Value = VehIsDiscrete(Field)
				? ExoVeh::ClampFieldValue(Field, FMath::RoundToFloat(Value))
				: VehSnapValue(Field, Value);
			const double Now = FPlatformTime::Seconds();
			const bool bSameTarget = (MoveLastSentBlock == BlockIdx && MoveLastSentField == Field);
			if (bSameTarget && FMath::Abs(Value - MoveLastSentValue) < 0.004f)
			{
				if (bMovePending && MovePendingBlock == BlockIdx && MovePendingField == Field)
				{
					bMovePending = false; // pending value resolved back to what was already sent
				}
				return; // duplicate: do not spam the server
			}
			if (bThrottle && bSameTarget && (Now - MoveLastSendTime) < 0.1)
			{
				bMovePending = true;
				MovePendingBlock = BlockIdx;
				MovePendingField = Field;
				MovePendingValue = Value;
				return;
			}
			AExoPlayerController* PC = GetPC();
			UExoConstructionSubsystem* Con = GetCon();
			if (!PC || !Con)
			{
				return;
			}
			FExoConRequest Req;
			Req.Type = (uint8)EExoConRequestType::SetVehicleSettings;
			Req.A = PanelStructureId();
			Req.B = BlockIdx;
			Req.C = (int32)Field;
			Req.FloatA = Value;
			Con->SendRequest(PC, Req);
			MoveLastSentBlock = BlockIdx;
			MoveLastSentField = Field;
			MoveLastSentValue = Value;
			MoveLastSendTime = Now;
			bMovePending = false;
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetVehicleSettings request struct=%d block=%d field=%d value=%.3f."), Req.A, BlockIdx, Req.C, Value);
		}

		/** Flushes a skipped slider-drag value once the 0.1 s throttle window elapsed (e.g. cursor held still). */
		void TickMoveDrag()
		{
			if (!bMovePending)
			{
				return;
			}
			if (FPlatformTime::Seconds() - MoveLastSendTime < 0.1)
			{
				return;
			}
			const int32 B = MovePendingBlock;
			const EExoVehicleField F = MovePendingField;
			const float V = MovePendingValue;
			bMovePending = false;
			SendVehicleValue(B, F, V, false);
		}

		void CancelMoveDrag()
		{
			bMoveDragActive = false;
			bMovePending = false;
			MoveDragBlock = INDEX_NONE;
		}

		void BeginMoveDrag(const FMoveSliderVis& Sl)
		{
			bMoveDragActive = true;
			bMovePending = false;
			MoveDragBlock = Sl.Block;
			MoveDragField = Sl.Field;
			MoveDragTrackX = Sl.Track.X;
			MoveDragTrackW = FMath::Max(1.f, Sl.Track.W);
			MoveDragMin = Sl.Min;
			MoveDragMax = Sl.Max;
			MoveDragValue = GetLiveFieldValue(Sl.Block, Sl.Field);
		}

		/** Maps the cursor X (independent of Y, so the drag survives leaving the bar vertically) onto the slider range. */
		void ApplyMoveDragAt(const FVector2D& P, bool bThrottle)
		{
			if (!bMoveDragActive || MoveDragBlock == INDEX_NONE)
			{
				return;
			}
			const float Frac = FMath::Clamp((static_cast<float>(P.X) - MoveDragTrackX) / MoveDragTrackW, 0.f, 1.f);
			const float Raw = MoveDragMin + (MoveDragMax - MoveDragMin) * Frac;
			const float Val = VehSnapValue(MoveDragField, Raw);
			MoveDragValue = Val;
			SendVehicleValue(MoveDragBlock, MoveDragField, Val, bThrottle);
		}

		// ------------------------------------------------------------------------------------------------------------
		// Snapshot queries
		// ------------------------------------------------------------------------------------------------------------
		const FExoMachineRecipe* RecipeAt(int32 RecipeIndex) const
		{
			return Layout.Recipes.IsValidIndex(RecipeIndex) ? Layout.Recipes[RecipeIndex] : nullptr;
		}

		bool IsRecipeCapable(const FExoMachineRecipe& R) const
		{
			if (ExoIndustry::IsAdvancedRecipe(R))
			{
				return Layout.NumAdvancedAsm > 0;
			}
			return (Layout.NumRegularAsm + Layout.NumAdvancedAsm) > 0;
		}

		int32 QueueCountForRecipe(const FExoMachineRecipe& R) const
		{
			const int32* Found = Layout.RecipeQueueCounts.Find(R.Id);
			return Found ? *Found : 0;
		}

		int32 BaseCountOf(FName ItemId) const
		{
			const int32* Found = Layout.BaseItemCounts.Find(ItemId);
			return Found ? *Found : 0;
		}

		FExoItemStack GetSlotStack(const PBPSlotVis& V) const
		{
			if (V.Kind == 1)
			{
				const AExoPlayerController* PC = GetPC();
				const UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
				if (Inv && V.Slot >= 0)
				{
					const TArray<FExoItemStack>& Slots = Inv->GetSlots();
					if (Slots.IsValidIndex(V.Slot))
					{
						return Slots[V.Slot];
					}
				}
				return FExoItemStack();
			}
			UExoConstructionSubsystem* Con = GetCon();
			const UExoUISubsystem* U = UI.Get();
			const FExoBlockInstance* B = nullptr;
			const FExoBlockDef* D = nullptr;
			if (Con && U && Con->GetBlock(PanelStructureId(), V.Block, B, D) && B && V.Slot >= 0)
			{
				const TArray<FExoItemStack>& Arr = (V.Inv == 1) ? B->OutputItems : B->InputItems;
				if (Arr.IsValidIndex(V.Slot))
				{
					return Arr[V.Slot];
				}
			}
			return FExoItemStack();
		}

		/** Client-side drop hint (server validates authoritatively); mirrors the MoveItem / MoveItemBetween rules. */
		bool IsValidDropTarget(const PBPSlotVis& Dst) const
		{
			if (DragSlot < 0 || DragItem.IsNone() || Dst.Slot < 0)
			{
				return false;
			}
			if (Dst.Kind == DragKind)
			{
				if (DragKind == 1)
				{
					return false; // player → player reordering is not part of the base panel
				}
				// base → base (A ↔ B): different block or different inventory of the same machine.
				if (Dst.Block == DragBlock && Dst.Inv == DragInv)
				{
					return false;
				}
				if (Dst.Block == DragBlock)
				{
					return false; // MoveItemBetween moves between two different blocks of the structure
				}
				return true;
			}
			UExoConstructionSubsystem* Con = GetCon();
			const UExoUISubsystem* U = UI.Get();
			if (!Con || !U)
			{
				return false;
			}
			const TSharedPtr<FExoStructure> S = Con->FindStructure(PanelStructureId());
			if (!S.IsValid())
			{
				return false;
			}
			if (Dst.Kind == 0)
			{
				// player → base: only into input / container storage of a block that accepts the item.
				if (Dst.Inv != 0 || DragKind != 1)
				{
					return false;
				}
				const FExoBlockInstance* B = nullptr;
				const FExoBlockDef* D = nullptr;
				if (!Con->GetBlock(S->Id, Dst.Block, B, D) || !B || !D)
				{
					return false;
				}
				return D->bStoresItems && B->IsComplete() && D->InputSlots > 0 && ExoItemNetwork::BlockAcceptsItem(*S, *B, *D, DragItem);
			}
			// base → player: always allowed (player → player is rejected above).
			return Dst.Kind == 1;
		}

		void HandleDrop(const FVector2D& P)
		{
			const int32 To = HitSlot(P);
			if (To == INDEX_NONE || DragSlot < 0)
			{
				return;
			}
			const PBPSlotVis& Dst = Layout.Slots[To];
			if (!IsValidDropTarget(Dst))
			{
				return;
			}
			UExoUISubsystem* U = UI.Get();
			UExoConstructionSubsystem* Con = GetCon();
			AExoPlayerController* PC = GetPC();
			if (!U || !Con || !PC)
			{
				return;
			}
			const int32 Sid = PanelStructureId();
			int32 Count = 0;
			if (DragSplit && DragCount >= 2)
			{
				Count = FMath::Max(1, DragCount / 2);
			}
			if (DragKind == 0 && Dst.Kind == 0)
			{
				// base storage → base storage: MoveItemBetween {A=StructureId, B=FromBlock, C=FromInv, D=FromSlot, E=ToBlock, F=ToInv, G=ToSlot, FloatA=count}
				FExoConRequest Req;
				Req.Type = (uint8)EExoConRequestType::MoveItemBetween;
				Req.A = Sid;
				Req.B = DragBlock;
				Req.C = DragInv;
				Req.D = DragSlot;
				Req.E = Dst.Block;
				Req.F = Dst.Inv;
				Req.G = Dst.Slot;
				Req.FloatA = static_cast<float>(Count);
				Con->SendRequest(PC, Req);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: MoveItemBetween request struct=%d from=%d:%d:%d to=%d:%d:%d count=%d item=%s."),
					Sid, DragBlock, DragInv, DragSlot, Dst.Block, Dst.Inv, Dst.Slot, Count, *DragItem.ToString());
			}
			else if (DragKind == 0 && Dst.Kind == 1)
			{
				// base → player: MoveItem {A=StructureId, B=block, C=fromInv, D=fromSlot, E=2, F=playerSlot, G=count, Key=ItemId}
				FExoConRequest Req;
				Req.Type = (uint8)EExoConRequestType::MoveItem;
				Req.A = Sid;
				Req.B = DragBlock;
				Req.C = DragInv;
				Req.D = DragSlot;
				Req.E = 2;
				Req.F = Dst.Slot;
				Req.G = Count;
				Req.Key = DragItem;
				Con->SendRequest(PC, Req);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: MoveItem request structure=%d block=%d from=%d:%d to=2:%d count=%d item=%s (base -> player)."),
					Sid, DragBlock, DragInv, DragSlot, Dst.Slot, Count, *DragItem.ToString());
			}
			else if (DragKind == 1 && Dst.Kind == 0)
			{
				// player → base: MoveItem {A=StructureId, B=toBlock, C=2, D=playerSlot, E=toInv, F=blockSlot, G=count, Key=ItemId}
				FExoConRequest Req;
				Req.Type = (uint8)EExoConRequestType::MoveItem;
				Req.A = Sid;
				Req.B = Dst.Block;
				Req.C = 2;
				Req.D = DragSlot;
				Req.E = Dst.Inv;
				Req.F = Dst.Slot;
				Req.G = Count;
				Req.Key = DragItem;
				Con->SendRequest(PC, Req);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: MoveItem request structure=%d block=%d from=2:%d to=%d:%d count=%d item=%s (player -> base)."),
					Sid, Dst.Block, DragSlot, Dst.Inv, Dst.Slot, Count, *DragItem.ToString());
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Hit testing (valid after ComputeLayout)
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

		/** Sidebar functional row under P (INDEX_NONE when over a group row / divider / outside). */
		int32 SideFuncRowAt(const FVector2D& P) const
		{
			const FBPLayout& L = Layout;
			if (!L.SideList.Contains(P))
			{
				return INDEX_NONE;
			}
			const float LocalY = static_cast<float>(P.Y) - L.SideList.Y + L.SideScroll;
			const int32 Count = L.SideFuncRows.Num();
			if (LocalY < 0.f || LocalY >= static_cast<float>(Count) * L.SideFuncStride)
			{
				return INDEX_NONE;
			}
			const int32 Row = FMath::FloorToInt(LocalY / L.SideFuncStride);
			const float InRow = LocalY - static_cast<float>(Row) * L.SideFuncStride;
			return (Row >= 0 && Row < Count && InRow <= L.SideFuncH) ? Row : INDEX_NONE;
		}

		// ------------------------------------------------------------------------------------------------------------
		// Layout
		// ------------------------------------------------------------------------------------------------------------
		const FStorageRef* FindStorageRef(int32 Block) const
		{
			for (const FStorageRef& SR : Layout.Storages)
			{
				if (SR.Block == Block)
				{
					return &SR;
				}
			}
			return nullptr;
		}

		void ComputeLayout(const FVector2D& Size) const
		{
			ExoItems::EnsureInit();
			ExoBlocks::EnsureInit();
			ExoIndustry::EnsureInit();

			FBPLayout& L = Layout;
			L = FBPLayout();
			L.Size = Size;
			const float S = ExoUI::Scale(Size);
			L.S = S;
			UExoUISubsystem* U = UI.Get();
			UExoConstructionSubsystem* Con = GetCon();
			TSharedPtr<FExoStructure> StructPtr = (U && Con) ? Con->FindStructure(PanelStructureId()) : nullptr;
			if (!U || !StructPtr.IsValid())
			{
				return;
			}
			const FExoStructure& Struct = *StructPtr;
			const int32 Sid = Struct.Id;
			const int32 LocalPid = GetLocalPlayerId();
			L.Tab = FMath::Clamp(U->GetBasePanelTab(), 0, 4);

			// ---- panel frame ----
			const float Margin = 14.f * S;
			const float PW = FMath::Min(1500.f * S, FMath::Max(360.f * S, static_cast<float>(Size.X) - Margin * 2.f));
			const float PH = FMath::Min(900.f * S, FMath::Max(260.f * S, static_cast<float>(Size.Y) - Margin * 2.f));
			const float PX = (static_cast<float>(Size.X) - PW) * 0.5f;
			const float PY = (static_cast<float>(Size.Y) - PH) * 0.5f;
			L.Panel = FBPRect(PX, PY, PW, PH);
			L.HeaderIcon = FVector2D(PX + 36.f * S, PY + 30.f * S);
			L.CloseBtn = FBPRect(PX + PW - 46.f * S, PY + 15.f * S, 30.f * S, 30.f * S);
			L.FooterSepY = PY + PH - 32.f * S;
			L.FooterCY = PY + PH - 16.f * S;
			{
				// reserve the power pill width (measured with a sample string so the header layout stays stable)
				const float PillW = static_cast<float>(ExoUI::MeasureText(FString::Printf(TEXT("%s: +000.0 %s"), *EXOLOC("Баланс сети", "Grid balance"), *EXOLOC("Вт", "W")), 11.5f * S, true).X) + 40.f * S + 8.f * S;
				L.PowerPill = FBPRect(L.CloseBtn.X - 40.f * S - PillW, PY + 16.f * S, PillW, 28.f * S);
			}
			// tabs
			{
				const float TabY = PY + 62.f * S;
				const float TabH = 44.f * S;
				const float TabW[5] = { 228.f * S, 306.f * S, 196.f * S, 176.f * S, 172.f * S };
				float TX = PX + 18.f * S;
				for (int32 i = 0; i < 5; ++i)
				{
					L.TabRect[i] = FBPRect(TX, TabY, TabW[i], TabH);
					TX += TabW[i] + 8.f * S;
					if (i == 1)
					{
						TX += 8.f * S; // separator gap before the secondary tabs
					}
				}
			}
			const float BodyTop = PY + 116.f * S;
			const float BodyBottom = L.FooterSepY - 10.f * S;
			L.Sidebar = FBPRect(PX + 16.f * S, BodyTop, 270.f * S, BodyBottom - BodyTop);
			L.SideList = FBPRect(L.Sidebar.X + 6.f * S, L.Sidebar.Y + L.SideHeaderH, L.Sidebar.W - 12.f * S, L.Sidebar.H - L.SideHeaderH - 6.f * S);
			L.Content = FBPRect(L.Sidebar.R() + 12.f * S, BodyTop, (PX + PW - 16.f * S) - (L.Sidebar.R() + 12.f * S), BodyBottom - BodyTop);
			const FBPRect& C = L.Content;
			const float Gap = 12.f * S;

			// ---- summary + permissions (live snapshot) ----
			L.Summary = ExoBase::GatherBase(*Con, Sid);
			const FExoBaseSummary& Sum = L.Summary;
			L.bIsOwner = (Sum.OwnerPlayerId == LocalPid);
			L.bCanUse = L.bIsOwner || Struct.AccessMode >= 1 || Sum.AllowedUsePlayers.Contains(LocalPid);
			L.bCanBuild = L.bIsOwner || Struct.AccessMode == 2 || Sum.AllowedBuildPlayers.Contains(LocalPid);

			// ---- sidebar rows (functional / storage blocks, then construction groups) ----
			L.SideFuncRows.Reset();
			L.SideGroups.Reset();
			for (int32 i = 0; i < Struct.Blocks.Num(); ++i)
			{
				const FExoBlockInstance& B = Struct.Blocks[i];
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (Def && B.IsComplete() && IsListedFunctional(*Def))
				{
					L.SideFuncRows.Add(i);
				}
			}
			{
				TMap<int32, int32> GroupIdx;
				for (int32 i = 0; i < Struct.Blocks.Num(); ++i)
				{
					const FExoBlockInstance& B = Struct.Blocks[i];
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (!Def || (B.IsComplete() && IsListedFunctional(*Def)))
					{
						continue;
					}
					const int32 Fam = static_cast<int32>(Def->Family);
					if (const int32* Found = GroupIdx.Find(Fam))
					{
						L.SideGroups[*Found].Count++;
					}
					else
					{
						FSideGroup G;
						G.Family = Def->Family;
						G.Count = 1;
						G.RepBlock = i;
						const int32 NewIdx = L.SideGroups.Add(G);
						GroupIdx.Add(Fam, NewIdx);
					}
				}
				L.SideGroups.Sort([](const FSideGroup& A, const FSideGroup& B) { return static_cast<int32>(A.Family) < static_cast<int32>(B.Family); });
			}
			{
				float Total = static_cast<float>(L.SideFuncRows.Num()) * L.SideFuncStride;
				if (L.SideGroups.Num() > 0)
				{
					Total += L.SideGroupTitleH + static_cast<float>(L.SideGroups.Num()) * L.SideGroupStride;
				}
				L.SideMaxScroll = FMath::Max(0.f, Total - L.SideList.H + 4.f * S);
				SideScroll = FMath::Clamp(SideScroll, 0.f, L.SideMaxScroll);
				L.SideScroll = SideScroll;
			}

			// ---- storages, item totals, assemblers ----
			L.Storages.Reset();
			L.BaseItemCounts.Reset();
			L.TotalStorageSlots = 0;
			L.UsedStorageSlots = 0;
			{
				TSet<int32> Visited;
				for (const FExoBaseStorage& St : Sum.Storages)
				{
					if (St.BlockIndex < 0 || !Struct.Blocks.IsValidIndex(St.BlockIndex) || Visited.Contains(St.BlockIndex))
					{
						continue;
					}
					const FExoBlockInstance& B = Struct.Blocks[St.BlockIndex];
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (!Def || !Def->bStoresItems || !B.IsComplete())
					{
						continue;
					}
					Visited.Add(St.BlockIndex);
					FStorageRef SR;
					SR.Block = St.BlockIndex;
					SR.InSlots = B.InputItems.Num();
					SR.OutSlots = B.OutputItems.Num();
					SR.Def = Def;
					if (SR.InSlots <= 0 && SR.OutSlots <= 0)
					{
						continue;
					}
					L.Storages.Add(SR);
					L.TotalStorageSlots += SR.InSlots + SR.OutSlots;
					for (const FExoItemStack& It : B.InputItems)
					{
						if (!It.IsEmpty())
						{
							L.BaseItemCounts.FindOrAdd(It.ItemId) += It.Count;
							++L.UsedStorageSlots;
						}
					}
					for (const FExoItemStack& It : B.OutputItems)
					{
						if (!It.IsEmpty())
						{
							L.BaseItemCounts.FindOrAdd(It.ItemId) += It.Count;
							++L.UsedStorageSlots;
						}
					}
				}
			}
			L.Assemblers.Reset();
			L.NumRegularAsm = 0;
			L.NumAdvancedAsm = 0;
			for (int32 i = 0; i < Struct.Blocks.Num(); ++i)
			{
				const FExoBlockInstance& B = Struct.Blocks[i];
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (Def && B.IsComplete() && IsAssemblerDef(*Def))
				{
					L.Assemblers.Add(i);
					if (Def->Family == EExoBlockFamily::AssemblerAdvanced) { ++L.NumAdvancedAsm; }
					else { ++L.NumRegularAsm; }
				}
			}
			L.Recipes = ExoIndustry::AssemblerRecipes();
			// Queue totals per recipe across capable assemblers.
			L.RecipeQueueCounts.Reset();
			for (const FExoMachineRecipe* R : L.Recipes)
			{
				if (!R)
				{
					continue;
				}
				int32 Total = 0;
				for (const int32 BlockIdx : L.Assemblers)
				{
					const FExoBlockInstance& B = Struct.Blocks[BlockIdx];
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (!Def || !ExoIndustry::RecipeAllowedForBlock(*Def, *R))
					{
						continue;
					}
					for (const FExoQueueItem& Q : B.Queue)
					{
						if (Q.RecipeId == R->Id)
						{
							Total += FMath::Max(0, Q.Count);
						}
					}
				}
				L.RecipeQueueCounts.Add(R->Id, Total);
			}

			// ---- sidebar selection validation ----
			auto IsValidSel = [&](int32 Block, int32 Inv) -> bool
			{
				if (!Struct.Blocks.IsValidIndex(Block))
				{
					return false;
				}
				if (Inv == 0)
				{
					return Struct.Blocks[Block].InputItems.Num() > 0;
				}
				return Inv == 1 && Struct.Blocks[Block].OutputItems.Num() > 0;
			};
			int32 SelA = U->GetBasePanelSelA();
			int32 SelAInv = U->GetBasePanelSelAInv();
			int32 SelB = U->GetBasePanelSelB();
			int32 SelBInv = U->GetBasePanelSelBInv();
			bool bSelChanged = false;
			if (!IsValidSel(SelA, SelAInv))
			{
				SelA = INDEX_NONE;
				SelAInv = 0;
				SelB = INDEX_NONE;
				SelBInv = 0;
				bSelChanged = true;
				for (const FStorageRef& SR : L.Storages)
				{
					if (SR.OutSlots == 0 && SR.InSlots > 0)
					{
						SelA = SR.Block;
						break;
					}
					if (SelA == INDEX_NONE && SR.InSlots > 0)
					{
						SelA = SR.Block;
					}
				}
				if (SelA != INDEX_NONE)
				{
					const FStorageRef* SRA = FindStorageRef(SelA);
					if (SRA && SRA->OutSlots > 0)
					{
						SelB = SelA;
						SelBInv = 1;
					}
					else
					{
						// Prefer another container as B, else the first other storage block.
						for (const FStorageRef& SR : L.Storages)
						{
							if (SR.Block != SelA && SR.InSlots > 0 && SR.OutSlots == 0)
							{
								SelB = SR.Block;
								SelBInv = 0;
								break;
							}
						}
						if (SelB == INDEX_NONE)
						{
							for (const FStorageRef& SR : L.Storages)
							{
								if (SR.Block != SelA && SR.InSlots > 0)
								{
									SelB = SR.Block;
									SelBInv = 0;
									break;
								}
							}
						}
					}
				}
			}
			if (SelB != INDEX_NONE && !IsValidSel(SelB, SelBInv))
			{
				SelB = INDEX_NONE;
				SelBInv = 0;
				bSelChanged = true;
			}
			if (SelB != INDEX_NONE && SelB == SelA && SelBInv == SelAInv)
			{
				SelB = INDEX_NONE;
				SelBInv = 0;
				bSelChanged = true;
			}
			if (bSelChanged)
			{
				U->SetBasePanelSelection(SelA, SelAInv, SelB, SelBInv);
			}
			L.SelA = SelA;
			L.SelAInv = SelAInv;
			L.SelB = SelB;
			L.SelBInv = SelBInv;

			// ========================================================================================================
			// Tab 0: Overview
			// ========================================================================================================
			if (L.Tab == 0)
			{
				L.bPilot = IsPilotMode();
				float TopY = C.Y;
				if (L.bPilot)
				{
					// Pilot seat mode: the dynamics & buoyancy card block comes first; the summary cards tighten up so the
					// respawn / info panels still fit underneath.
					L.CardH1 = 132.f * S;
					L.CardH2 = 104.f * S;
					L.DynCard = FBPRect(C.X, C.Y, C.W, 196.f * S);
					TopY = L.DynCard.B() + 10.f * S;
				}
				const float TopGap = L.bPilot ? 10.f * S : Gap;
				const float CW3 = (C.W - Gap * 2.f) / 3.f;
				L.Card[0] = FBPRect(C.X, TopY, CW3, L.CardH1);
				L.Card[1] = FBPRect(C.X + CW3 + Gap, TopY, CW3, L.CardH1);
				L.Card[2] = FBPRect(C.X + (CW3 + Gap) * 2.f, TopY, CW3, L.CardH1);
				const float CW2 = (C.W - Gap) * 0.5f;
				const float Y2 = TopY + L.CardH1 + TopGap;
				L.Card[3] = FBPRect(C.X, Y2, CW2, L.CardH2);
				L.Card[4] = FBPRect(C.X + CW2 + Gap, Y2, CW2, L.CardH2);
				const float Y3 = Y2 + L.CardH2 + TopGap;
				const float H3 = FMath::Max(96.f * S, C.B() - Y3);
				const float RespW = (C.W - Gap) * 0.56f;
				L.RespawnPanel = FBPRect(C.X, Y3, RespW, H3);
				L.InfoPanel = FBPRect(C.X + RespW + Gap, Y3, C.W - RespW - Gap, H3);
				const float BtnW = FMath::Min(350.f * S, RespW - 48.f * S);
				const float BtnH = 50.f * S;
				L.RespawnBtn = FBPRect(L.RespawnPanel.X + (RespW - BtnW) * 0.5f, L.RespawnPanel.B() - 20.f * S - BtnH, BtnW, BtnH);
			}
			// ========================================================================================================
			// Tab 1: Component crafting
			// ========================================================================================================
			else if (L.Tab == 1)
			{
				const float StripH = 126.f * S;
				L.MachineCard = FBPRect(C.X, C.Y, C.W, StripH);
				L.MachineView = FBPRect(C.X + 10.f * S, C.Y + 32.f * S, C.W - 20.f * S, StripH - 40.f * S);
				L.MachineMaxScroll = FMath::Max(0.f, static_cast<float>(L.Assemblers.Num()) * L.MachineRowStride - L.MachineView.H - 4.f * S);
				MachineScroll = FMath::Clamp(MachineScroll, 0.f, L.MachineMaxScroll);
				L.MachineScroll = MachineScroll;

				const float RecY = C.Y + StripH + Gap;
				L.RecipeCard = FBPRect(C.X, RecY, C.W, FMath::Max(80.f * S, C.B() - RecY));
				L.RecipeView = FBPRect(C.X + 10.f * S, RecY + 36.f * S, C.W - 20.f * S, FMath::Max(20.f * S, L.RecipeCard.H - 44.f * S));

				L.CraftRows.Reset();
				bool bRegHeader = false;
				bool bAdvHeader = false;
				for (int32 i = 0; i < L.Recipes.Num(); ++i)
				{
					const FExoMachineRecipe* R = L.Recipes[i];
					if (!R)
					{
						continue;
					}
					const bool bAdv = ExoIndustry::IsAdvancedRecipe(*R);
					if (!bAdv && !bRegHeader)
					{
						FCraftRowItem Hdr; Hdr.bHeader = true; Hdr.Recipe = R;
						L.CraftRows.Add(Hdr);
						bRegHeader = true;
					}
					if (bAdv && !bAdvHeader)
					{
						FCraftRowItem Hdr; Hdr.bHeader = true; Hdr.Recipe = R;
						L.CraftRows.Add(Hdr);
						bAdvHeader = true;
					}
					FCraftRowItem It; It.bHeader = false; It.Recipe = R;
					L.CraftRows.Add(It);
				}
				float TotalH = 0.f;
				for (int32 i = 0; i < L.CraftRows.Num(); ++i)
				{
					const bool bLast = (i == L.CraftRows.Num() - 1);
					TotalH += L.CraftRows[i].bHeader ? L.CraftHeaderH : (L.CraftRowStride - (bLast ? (L.CraftRowStride - L.CraftRowH) : 0.f));
				}
				L.CraftMaxScroll = FMath::Max(0.f, TotalH - L.RecipeView.H + 4.f * S);
				CraftScroll = FMath::Clamp(CraftScroll, 0.f, L.CraftMaxScroll);
				L.CraftScroll = CraftScroll;

				// +/- hit rectangles (built with the same walk as the painter)
				L.RecipeBtns.Reset();
				{
					float Y = L.RecipeView.Y - L.CraftScroll;
					for (int32 i = 0; i < L.CraftRows.Num(); ++i)
					{
						const FCraftRowItem& Row = L.CraftRows[i];
						if (Row.bHeader)
						{
							Y += L.CraftHeaderH;
							continue;
						}
						const FBPRect RowR(L.RecipeView.X, Y, L.RecipeView.W, L.CraftRowH);
						if (RowR.B() >= L.RecipeView.Y - 2.f * S && RowR.Y <= L.RecipeView.B() + 2.f * S && Row.Recipe)
						{
							const float Btn = 30.f * S;
							const float BtnY = RowR.Y + (RowR.H - Btn) * 0.5f;
							const float PlusX = RowR.R() - 12.f * S - Btn;
							const float MinusX = PlusX - 6.f * S - Btn;
							const int32 RecipeIdx = L.Recipes.IndexOfByKey(Row.Recipe);
							FRecipeBtnVis Plus; Plus.Rect = FBPRect(PlusX, BtnY, Btn, Btn); Plus.RecipeIndex = RecipeIdx; Plus.Delta = 1;
							FRecipeBtnVis Minus; Minus.Rect = FBPRect(MinusX, BtnY, Btn, Btn); Minus.RecipeIndex = RecipeIdx; Minus.Delta = -1;
							L.RecipeBtns.Add(Plus);
							L.RecipeBtns.Add(Minus);
						}
						Y += L.CraftRowStride;
					}
				}
			}
			// ========================================================================================================
			// Tab 2: Inventories
			// ========================================================================================================
			else if (L.Tab == 2)
			{
				auto IsMachineBlock = [&](int32 Blk) -> bool
				{
					if (!Struct.Blocks.IsValidIndex(Blk))
					{
						return false;
					}
					const FExoBlockInstance& B = Struct.Blocks[Blk];
					const FExoBlockDef* D = ExoBlocks::Find(B.DefId);
					return D && B.IsComplete() && IsMachineDef(*D);
				};
				L.MachineStripBlock = INDEX_NONE;
				if (IsMachineBlock(SelA)) { L.MachineStripBlock = SelA; }
				else if (IsMachineBlock(SelB)) { L.MachineStripBlock = SelB; }
				float TopY = C.Y;
				if (L.MachineStripBlock != INDEX_NONE)
				{
					L.MachineStrip = FBPRect(C.X, C.Y, C.W, 64.f * S);
					TopY = C.Y + 64.f * S + Gap;
				}
				const float CardH = FMath::Max(120.f * S, C.B() - TopY);
				const float PlayerW = 324.f * S;
				const float StorageW = FMath::FloorToFloat((C.W - PlayerW - Gap * 2.f) * 0.5f);
				L.CardA = FBPRect(C.X, TopY, StorageW, CardH);
				L.CardB = FBPRect(C.X + StorageW + Gap, TopY, StorageW, CardH);
				L.CardC = FBPRect(L.CardB.R() + Gap, TopY, C.W - (StorageW + Gap) * 2.f, CardH);
				L.SwapBtn = FBPRect(L.CardB.R() - 38.f * S, L.CardB.Y + 14.f * S, 26.f * S, 26.f * S);

				L.Slots.Reset();
				auto AddStorageSlots = [&](const FBPRect& Card, int32 Block, int32 Inv)
				{
					if (Block == INDEX_NONE || !Struct.Blocks.IsValidIndex(Block))
					{
						return;
					}
					const FExoBlockInstance& B = Struct.Blocks[Block];
					const TArray<FExoItemStack>& Arr = (Inv == 1) ? B.OutputItems : B.InputItems;
					const int32 N = Arr.Num();
					const int32 Cols = 8;
					const float GridW = static_cast<float>(Cols) * L.StorageCell + static_cast<float>(Cols - 1) * L.StorageGap;
					const float GX = Card.X + (Card.W - GridW) * 0.5f;
					const float GY = Card.Y + 72.f * S;
					for (int32 i = 0; i < N; ++i)
					{
						PBPSlotVis V;
						V.Kind = 0;
						V.Block = Block;
						V.Inv = Inv;
						V.Slot = i;
						V.Rect = FBPRect(GX + static_cast<float>(i % Cols) * (L.StorageCell + L.StorageGap), GY + static_cast<float>(i / Cols) * (L.StorageCell + L.StorageGap), L.StorageCell, L.StorageCell);
						L.Slots.Add(V);
					}
				};
				AddStorageSlots(L.CardA, SelA, SelAInv);
				if (SelB != INDEX_NONE)
				{
					AddStorageSlots(L.CardB, SelB, SelBInv);
				}
				// player inventory grid + hotbar row
				{
					const float GridW = 8.f * L.PlayerCell + 7.f * L.PlayerGap;
					const float GX = L.CardC.X + (L.CardC.W - GridW) * 0.5f;
					const float GY = L.CardC.Y + 62.f * S;
					L.PlayerGridOrigin = FVector2D(GX, GY);
					for (int32 i = 0; i < UExoInventoryComponent::NumSlots; ++i)
					{
						PBPSlotVis V;
						V.Kind = 1;
						V.Inv = 2;
						V.Slot = i;
						V.Rect = FBPRect(GX + static_cast<float>(i % 8) * (L.PlayerCell + L.PlayerGap), GY + static_cast<float>(i / 8) * (L.PlayerCell + L.PlayerGap), L.PlayerCell, L.PlayerCell);
						L.Slots.Add(V);
					}
					const float HotY = GY + 6.f * L.PlayerCell + 5.f * L.PlayerGap + 34.f * S;
					L.HotbarOrigin = FVector2D(GX, HotY);
					const AExoPlayerController* PC = GetPC();
					const UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
					for (int32 i = 0; i < UExoInventoryComponent::NumHotbar; ++i)
					{
						int32 SlotIdx = INDEX_NONE;
						if (Inv)
						{
							SlotIdx = Inv->GetHotbarSlot(i);
							if (SlotIdx < 0 || SlotIdx >= UExoInventoryComponent::NumSlots)
							{
								SlotIdx = INDEX_NONE;
							}
						}
						PBPSlotVis V;
						V.Kind = 1;
						V.Inv = 2;
						V.Slot = SlotIdx;
						V.bHotbarCell = true;
						V.HotbarCell = i;
						V.Rect = FBPRect(GX + static_cast<float>(i) * (L.PlayerCell + L.PlayerGap), HotY, L.PlayerCell, L.PlayerCell);
						L.Slots.Add(V);
					}
				}
			}
			// ========================================================================================================
			// Tab 3: Access
			// ========================================================================================================
			else if (L.Tab == 3)
			{
				const float Pad = 22.f * S;
				const float AX = C.X + Pad;
				const float AR = C.R() - Pad;
				L.AccessCard = FBPRect(C.X, C.Y, C.W, C.H);
				L.AccessRefreshBtn = FBPRect(AR - 116.f * S, C.Y + 12.f * S, 116.f * S, 28.f * S);
				const float ModeLabelW = static_cast<float>(ExoUI::MeasureText(FString::Printf(TEXT("%s:"), *EXOLOC("Режим доступа", "Access mode")), 12.5f * S, true).X) + 12.f * S;
				L.ModeBtns[0] = FBPRect(0, 0, 0, 0);
				{
					const TCHAR* Ru[3] = { TEXT("Частный"), TEXT("Общий доступ"), TEXT("Публичная стройка") };
					const TCHAR* En[3] = { TEXT("Private"), TEXT("Public use"), TEXT("Public build") };
					const float BtnY = C.Y + 44.f * S;
					const float BtnH = 34.f * S;
					float BX = AX + ModeLabelW;
					for (int32 i = 0; i < 3; ++i)
					{
						const FString Lbl = ExoLoc::Tr(Ru[i], En[i]);
						const float BW = static_cast<float>(ExoUI::MeasureText(Lbl, 12.f * S, true).X) + 34.f * S;
						L.ModeBtns[i] = FBPRect(BX, BtnY, BW, BtnH);
						BX += BW + 8.f * S;
					}
				}
				L.AccessHintY = C.Y + 94.f * S;
				const float ColCapY = C.Y + 140.f * S;
				L.AccessColCaptionsY = ColCapY;
				const float ListTop = ColCapY + 14.f * S;
				L.PlayerListView = FBPRect(AX, ListTop, AR - AX, FMath::Max(40.f * S, C.B() - Pad - ListTop));

				// ---- rows: owner, online players, offline players, synthetic offline granted ids ----
				L.AccessRows.Reset();
				const TArray<FExoPlayerInfo>& List = U->GetPlayerList();
				auto FindInfo = [&List](int32 Pid) -> const FExoPlayerInfo*
				{
					for (const FExoPlayerInfo& PInfo : List)
					{
						if (PInfo.PlayerId == Pid)
						{
							return &PInfo;
						}
					}
					return nullptr;
				};
				auto AddRow = [&](int32 Pid, const FString& InName, bool bOnline, bool bSynthetic)
				{
					for (const FAccessRow& Existing : L.AccessRows)
					{
						if (Existing.PlayerId == Pid)
						{
							return;
						}
					}
					FAccessRow Row;
					Row.PlayerId = Pid;
					Row.Name = InName.IsEmpty() ? FString::Printf(TEXT("%s #%d"), *EXOLOC("Игрок", "Player"), Pid) : InName;
					Row.bOnline = bOnline;
					Row.bOwner = (Pid == Sum.OwnerPlayerId);
					Row.bSelf = (Pid == LocalPid);
					Row.bSynthetic = bSynthetic;
					L.AccessRows.Add(Row);
				};
				{
					const FExoPlayerInfo* OwnerInfo = FindInfo(Sum.OwnerPlayerId);
					AddRow(Sum.OwnerPlayerId, OwnerInfo ? OwnerInfo->Name : FString(), OwnerInfo ? OwnerInfo->bOnline : true, false);
					for (const FExoPlayerInfo& PInfo : List)
					{
						if (PInfo.bOnline)
						{
							AddRow(PInfo.PlayerId, PInfo.Name, true, false);
						}
					}
					for (const FExoPlayerInfo& PInfo : List)
					{
						if (!PInfo.bOnline)
						{
							AddRow(PInfo.PlayerId, PInfo.Name, false, false);
						}
					}
					for (const int32 Pid : Sum.AllowedUsePlayers)
					{
						AddRow(Pid, FString(), false, true);
					}
					for (const int32 Pid : Sum.AllowedBuildPlayers)
					{
						AddRow(Pid, FString(), false, true);
					}
				}
				L.PlayerMaxScroll = FMath::Max(0.f, static_cast<float>(L.AccessRows.Num()) * L.PlayerRowStride - L.PlayerListView.H + 4.f * S);
				PlayerScroll = FMath::Clamp(PlayerScroll, 0.f, L.PlayerMaxScroll);
				L.PlayerScroll = PlayerScroll;

				// chip hit rectangles
				L.AccessChips.Reset();
				const float ChipH = 32.f * S;
				const float ChipW = FMath::Min(156.f * S, L.PlayerListView.W * 0.19f);
				const float RevokeW = 108.f * S;
				for (int32 r = 0; r < L.AccessRows.Num(); ++r)
				{
					const FAccessRow& Row = L.AccessRows[r];
					const float RY = L.PlayerListView.Y + static_cast<float>(r) * L.PlayerRowStride - L.PlayerScroll;
					const float CY = RY + (L.PlayerRowH - ChipH) * 0.5f;
					float RX = L.PlayerListView.R() - 12.f * S;
					if (Row.bSynthetic)
					{
						FAccessChipVis RC;
						RC.Rect = FBPRect(RX - RevokeW, CY, RevokeW, ChipH);
						RC.PlayerId = Row.PlayerId;
						RC.Bit = 2;
						L.AccessChips.Add(RC);
						RX -= RevokeW + 8.f * S;
					}
					FAccessChipVis Build;
					Build.Rect = FBPRect(RX - ChipW, CY, ChipW, ChipH);
					Build.PlayerId = Row.PlayerId;
					Build.Bit = 1;
					L.AccessChips.Add(Build);
					RX -= ChipW + 8.f * S;
					FAccessChipVis Use;
					Use.Rect = FBPRect(RX - ChipW, CY, ChipW, ChipH);
					Use.PlayerId = Row.PlayerId;
					Use.Bit = 0;
					L.AccessChips.Add(Use);
				}
			}
			// ========================================================================================================
			// Tab 4: Movement (Stage 5.6 vehicle units: summary strip, unit list, per-unit settings)
			// ========================================================================================================
			else if (L.Tab == 4)
			{
				// vehicle units = complete wheel / track blocks in block order
				for (int32 i = 0; i < Struct.Blocks.Num(); ++i)
				{
					const FExoBlockInstance& B = Struct.Blocks[i];
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (Def && B.IsComplete() && (Def->VehiclePart == EExoVehiclePart::Wheel || Def->VehiclePart == EExoVehiclePart::Track))
					{
						L.MoveUnits.Add(i);
					}
				}
				L.bMoveHasUnits = L.MoveUnits.Num() > 0;
				L.MoveSelBlock = INDEX_NONE;
				if (L.MoveUnits.Num() == 0)
				{
					MoveSelBlock = INDEX_NONE;
					MoveScroll = 0.f;
					L.MoveSelBlock = INDEX_NONE;
					return;
				}
				// keep the selection valid when blocks change (default = first unit)
				if (!L.MoveUnits.Contains(MoveSelBlock))
				{
					MoveSelBlock = L.MoveUnits[0];
				}
				L.MoveSelBlock = MoveSelBlock;

				// summary strip
				L.MoveSum = FBPRect(C.X, C.Y, C.W, 92.f * S);
				const float TopY = L.MoveSum.B() + 10.f * S;
				const float ColsH = FMath::Max(120.f * S, C.B() - TopY);
				const float ListW = FMath::Clamp(C.W * 0.34f, 230.f * S, 360.f * S);
				L.MoveListCard = FBPRect(C.X, TopY, ListW, ColsH);
				L.MoveListView = FBPRect(L.MoveListCard.X + 8.f * S, L.MoveListCard.Y + 34.f * S, L.MoveListCard.W - 16.f * S, FMath::Max(40.f * S, L.MoveListCard.H - 42.f * S));
				const float SetX = L.MoveListCard.R() + 8.f * S;
				L.MoveSetCard = FBPRect(SetX, TopY, FMath::Max(200.f * S, C.R() - SetX), ColsH);

				// unit rows + scroll
				L.MoveMaxScroll = FMath::Max(0.f, static_cast<float>(L.MoveUnits.Num()) * L.MoveRowStride - L.MoveRowH - L.MoveListView.H + 4.f * S);
				MoveScroll = FMath::Clamp(MoveScroll, 0.f, L.MoveMaxScroll);
				L.MoveScroll = MoveScroll;
				L.MoveRows.Reset();
				for (int32 u = 0; u < L.MoveUnits.Num(); ++u)
				{
					const float RY = L.MoveListView.Y + static_cast<float>(u) * L.MoveRowStride - L.MoveScroll;
					if (RY + L.MoveRowH < L.MoveListView.Y - 2.f * S || RY > L.MoveListView.B() + 2.f * S)
					{
						continue;
					}
					FMoveUnitRowVis Row;
					Row.Rect = FBPRect(L.MoveListView.X, RY, L.MoveListView.W, L.MoveRowH);
					Row.Block = L.MoveUnits[u];
					Row.UnitIdx = u;
					L.MoveRows.Add(Row);
				}

				// selected unit settings: header (56S) + clipped rows + note block at the bottom
				const float CardX = L.MoveSetCard.X;
				const float CardW = L.MoveSetCard.W;
				const float PadX = 18.f * S;
				const float RowX = CardX + PadX;
				const float RowR = CardX + CardW - PadX;
				const float NoteBlockH = (IsPilotMode() ? 70.f : 54.f) * S;
				L.MoveNoteTop = L.MoveSetCard.B() - NoteBlockH;
				L.MovePilotHintY = L.MoveNoteTop + 8.f * S;
				const float ViewTop = L.MoveSetCard.Y + 60.f * S;
				L.MoveSetView = FBPRect(RowX, ViewTop, RowR - RowX, FMath::Max(20.f * S, L.MoveNoteTop - ViewTop));

				const FExoBlockInstance& SelUnitBlk = Struct.Blocks[L.MoveSelBlock];
				const FExoBlockDef* SelDef = ExoBlocks::Find(SelUnitBlk.DefId);
				const EExoVehiclePart Part = SelDef ? SelDef->VehiclePart : EExoVehiclePart::None;
				L.MoveSliders.Reset();
				L.MoveChips.Reset();
				float Y = ViewTop;
				const float TrackH = 14.f * S;
				const float Btn = 24.f * S;
				for (int32 f = 0; f < (int32)EExoVehicleField::Count; ++f)
				{
					const EExoVehicleField Field = static_cast<EExoVehicleField>(f);
					if (!ExoVeh::IsFieldApplicable(Part, Field))
					{
						continue;
					}
					if (VehIsDiscrete(Field))
					{
						const float ChipH = 26.f * S;
						const float ChipCY = Y + 18.f * S;
						const float LabelW = static_cast<float>(ExoUI::MeasureText(VehFieldLabelDisp(Field) + TEXT(":"), 12.f * S, false).X) + 14.f * S;
						float CX = RowX + FMath::Max(150.f * S, LabelW);
						for (int32 v = 0; v < 4; ++v)
						{
							const FString Lbl = VehChipLabelDisp(Field, v);
							const float CW = static_cast<float>(ExoUI::MeasureText(Lbl, 11.5f * S, true).X) + 24.f * S;
							if (CX + CW > RowR)
							{
								break;
							}
							FMoveChipVis Chip;
							Chip.Rect = FBPRect(CX, ChipCY - ChipH * 0.5f, CW, ChipH);
							Chip.Block = L.MoveSelBlock;
							Chip.Field = Field;
							Chip.Value = v;
							L.MoveChips.Add(Chip);
							CX += CW + 6.f * S;
						}
						Y += 38.f * S;
					}
					else
					{
						const float RowH = 50.f * S;
						const float CY = Y + 36.f * S;
						FMoveSliderVis Sl;
						Sl.Row = FBPRect(RowX, Y, RowR - RowX, RowH);
						Sl.Minus = FBPRect(RowX, CY - Btn * 0.5f, Btn, Btn);
						Sl.Plus = FBPRect(RowR - Btn, CY - Btn * 0.5f, Btn, Btn);
						const float TrX = RowX + Btn + 8.f * S;
						const float TrW = FMath::Max(40.f * S, RowR - Btn - 8.f * S - TrX);
						Sl.Track = FBPRect(TrX, CY - TrackH * 0.5f, TrW, TrackH);
						Sl.Block = L.MoveSelBlock;
						Sl.Field = Field;
						VehFieldRange(Field, Sl.Min, Sl.Max, Sl.Step);
						L.MoveSliders.Add(Sl);
						Y += RowH;
					}
				}
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Paint helpers
		// ------------------------------------------------------------------------------------------------------------
		void DrawBar(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, const FBPRect& R, float Frac, const FLinearColor& FillCol) const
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

		void DrawCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, const FBPRect& R, const FLinearColor& Fill = FLinearColor(0.074f, 0.081f, 0.097f, 0.84f)) const
		{
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), 12.f * S, Fill, ExoUI::ColBorder, 1.f * S);
		}

		void DrawInfoRow(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float S, float LeftX, float RightX, float CY, const FString& Label, const FString& Value, const FLinearColor& ValueCol, bool bValueBold = true) const
		{
			DrawTextC(Out, Layer, Geo, LeftX, CY, Label, 12.f * S, ExoUI::ColTextDim, false);
			DrawTextC(Out, Layer + 1, Geo, RightX, CY, Value, 12.5f * S, ValueCol, bValueBold, 1.0f);
		}

		/** Small pill chip label. Returns its width. */
		float DrawPill(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Text, float FontPx, const FLinearColor& Fill, const FLinearColor& Border, const FLinearColor& TextCol, float PadX = 9.f) const
		{
			const float TW = static_cast<float>(ExoUI::MeasureText(Text, FontPx, true).X);
			const float W = TW + PadX * 2.f;
			const float H = FontPx * 1.75f;
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(X, CenterY - H * 0.5f), FVector2D(W, H), H * 0.5f, Fill, Border, 1.f);
			DrawTextC(Out, Layer + 1, Geo, X + W * 0.5f, CenterY, Text, FontPx, TextCol, true, 0.5f);
			return W;
		}

		float DrawKeyHint(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Key, const FString& Desc, float DescFont) const
		{
			const float S = Layout.S;
			const float KeyFont = 10.f * S;
			const float KW = FMath::Max(20.f * S, static_cast<float>(ExoUI::MeasureText(Key, KeyFont, true).X) + 11.f * S);
			const float KH = 18.f * S;
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(X, CenterY - KH * 0.5f), FVector2D(KW, KH), 4.5f * S, ExoUI::ColSlotHi, ExoUI::ColBorderHi, 1.f * S);
			DrawTextC(Out, Layer + 1, Geo, X + KW * 0.5f, CenterY, Key, KeyFont, ExoUI::ColText, true, 0.5f);
			const float DX = X + KW + 5.f * S;
			if (Desc.IsEmpty() || DescFont <= 0.f)
			{
				return DX;
			}
			const float DW = DrawTextC(Out, Layer + 1, Geo, DX, CenterY, Desc, DescFont, ExoUI::ColTextDim, false);
			return DX + DW;
		}

		/** Draws one item slot with hover/source/valid-target highlighting. */
		void DrawSlot(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const PBPSlotVis& V) const
		{
			const float S = Layout.S;
			const FExoItemStack St = GetSlotStack(V);
			const bool bHover = bMouseInside && Layout.Panel.Contains(LastMousePos) && V.Rect.Contains(LastMousePos);
			const bool bSource = bDragCandidate && V.Slot >= 0 && V.Kind == DragKind && V.Block == DragBlock && V.Inv == DragInv && V.Slot == DragSlot && !(DragKind == 1 && V.bHotbarCell);
			bool bValid = false;
			if (bDragging)
			{
				bValid = IsValidDropTarget(V);
			}
			FLinearColor Fill = bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot;
			FLinearColor Border = bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder;
			float BW = 1.f * S;
			if (bSource)
			{
				Border = ExoUI::ColAccent;
				BW = 1.6f * S;
			}
			else if (bValid)
			{
				Fill = FLinearColor(ExoUI::ColGreen.R, ExoUI::ColGreen.G, ExoUI::ColGreen.B, 0.16f);
				Border = ExoUI::ColGreen;
				BW = 1.6f * S;
			}
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(V.Rect.X, V.Rect.Y), FVector2D(V.Rect.W, V.Rect.H), 7.f * S, Fill, Border, BW);
			if (!St.IsEmpty())
			{
				const FExoItemDef* Def = ExoItems::Find(St.ItemId);
				const float IconA = (bSource && bDragging) ? 0.35f : 1.f;
				ExoUI::DrawItemIcon(Out, Layer + 1, Geo, V.Rect.Center(), V.Rect.W * 0.72f, Def ? Def->IconId : FName(TEXT("misc")), Def ? Def->Tint : FLinearColor::White, IconA);
				if (St.Count > 1)
				{
					ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(V.Rect.R() - 4.f * S, V.Rect.B() - 4.f * S), FString::FromInt(St.Count), 10.f * S, FLinearColor(1.f, 1.f, 1.f, IconA), true, 1.0f, true);
				}
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Sidebar (visible on every tab)
		// ------------------------------------------------------------------------------------------------------------
		void PaintSidebar(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			const UExoUISubsystem* U = UI.Get();
			const FBPRect& SB = L.Sidebar;
			DrawCard(Out, Layer, Geo, Sc, SB, FLinearColor(0.064f, 0.071f, 0.086f, 0.86f));
			// header
			ExoUI::DrawText(Out, Layer + 1, Geo, FVector2D(SB.X + 14.f * Sc, SB.Y + 12.f * Sc), EXOLOC("БЛОКИ БАЗЫ", "BASE BLOCKS"), 10.f * Sc, ExoUI::ColTextFaint, true);
			const int32 FuncCount = L.SideFuncRows.Num();
			int32 GroupTotal = 0;
			for (const FSideGroup& G : L.SideGroups) { GroupTotal += G.Count; }
			DrawTextC(Out, Layer + 1, Geo, SB.R() - 14.f * Sc, SB.Y + L.SideHeaderH * 0.5f, FString::Printf(TEXT("%d / %d"), FuncCount, S.Blocks.Num()), 10.5f * Sc, ExoUI::ColTextDim, true, 1.0f);
			ExoUI::DrawRect(Out, Layer + 1, Geo, FVector2D(SB.X + 12.f * Sc, SB.Y + L.SideHeaderH - 1.f * Sc), FVector2D(SB.W - 24.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));

			const FBPRect& V = L.SideList;
			Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));
			if (FuncCount == 0 && L.SideGroups.Num() == 0)
			{
				DrawTextC(Out, Layer + 2, Geo, V.X + V.W * 0.5f, V.Y + 40.f * Sc, EXOLOC("В базе пока нет блоков", "This base has no blocks yet"), 12.f * Sc, ExoUI::ColTextDim, false, 0.5f);
			}
			const bool bListHover = bMouseInside && V.Contains(LastMousePos);
			// functional / storage rows
			for (int32 Row = 0; Row < FuncCount; ++Row)
			{
				const float RY = V.Y + static_cast<float>(Row) * L.SideFuncStride - L.SideScroll;
				if (RY + L.SideFuncH < V.Y - 1.f * Sc || RY > V.B() + 1.f * Sc)
				{
					continue;
				}
				const int32 BlockIdx = L.SideFuncRows[Row];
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
				const FBPRect RowR(V.X, RY, V.W, L.SideFuncH);
				const bool bIsA = (BlockIdx == L.SelA);
				const bool bIsB = (BlockIdx == L.SelB);
				const bool bSel = bIsA || bIsB;
				const bool bHover = bListHover && RowR.Contains(LastMousePos);
				const FLinearColor Fill = bIsA ? FLinearColor(0.175f, 0.118f, 0.072f, 0.95f)
					: (bIsB ? FLinearColor(0.075f, 0.125f, 0.155f, 0.94f)
						: (bHover ? FLinearColor(0.115f, 0.125f, 0.145f, 0.90f) : FLinearColor(0.080f, 0.087f, 0.102f, 0.80f)));
				ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 10.f * Sc, Fill,
					bIsA ? ExoUI::ColAccent : (bIsB ? ExoUI::ColCyan : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder)), bSel ? 1.6f * Sc : 1.f * Sc);
				if (bIsA || bIsB)
				{
					ExoUI::DrawRounded(Out, Layer + 2, Geo, FVector2D(RowR.X + 0.5f * Sc, RowR.Y + 9.f * Sc), FVector2D(3.f * Sc, RowR.H - 18.f * Sc), 1.5f * Sc, bIsA ? ExoUI::ColAccent : ExoUI::ColCyan);
				}
				const float CY = RowR.Y + RowR.H * 0.5f;
				ExoUI::DrawItemIcon(Out, Layer + 4, Geo, FVector2D(RowR.X + 24.f * Sc, CY), 29.f * Sc, Def->IconId, Def->Tint, 1.f);
				const FPBState St = PBStateOfBlock(S, BlockIdx);
				const float TextX = RowR.X + 45.f * Sc;
				const float RightEdge = RowR.R() - 9.f * Sc;
				// A / B badges at the right of the name line
				float BadgeEnd = RightEdge;
				if (bIsA)
				{
					const float BW = DrawPill(Out, Layer + 4, Geo, RightEdge - 20.f * Sc, RowR.Y + 17.f * Sc, TEXT("A"), 9.5f * Sc, ExoUI::ColAccent, ExoUI::ColAccentHi, FLinearColor(0.07f, 0.07f, 0.08f, 1.f), 6.f * Sc);
					BadgeEnd = RightEdge - BW - 4.f * Sc;
				}
				if (bIsB && !(bIsA && L.SelBInv == L.SelAInv))
				{
					const float BW = DrawPill(Out, Layer + 4, Geo, BadgeEnd - 20.f * Sc, RowR.Y + 17.f * Sc, TEXT("B"), 9.5f * Sc, ExoUI::ColCyan, WithA(ExoUI::ColCyan, 0.8f), FLinearColor(0.05f, 0.08f, 0.10f, 1.f), 6.f * Sc);
					BadgeEnd -= BW + 4.f * Sc;
				}
				const float NameMaxW = FMath::Max(20.f * Sc, BadgeEnd - TextX - 4.f * Sc);
				ExoUI::DrawText(Out, Layer + 4, Geo, FVector2D(TextX, RowR.Y + 8.f * Sc), ExoUI::Ellipsize(ExoBlocks::DisplayName(Def->Id), 12.5f * Sc, bSel, NameMaxW), 12.5f * Sc, bSel ? ExoUI::ColText : FLinearColor(0.92f, 0.93f, 0.95f, 1.f), bSel);
				// second line: state dot + label ... quick metric
				const float Line2CY = RowR.Y + 38.f * Sc;
				const float MetricW = St.Metric.IsEmpty() ? 0.f : static_cast<float>(ExoUI::MeasureText(St.Metric, 10.5f * Sc, true).X);
				const float StateMaxW = FMath::Max(20.f * Sc, RightEdge - MetricW - 8.f * Sc - (TextX + 12.f * Sc));
				ExoUI::DrawCircle(Out, Layer + 4, Geo, FVector2D(TextX + 3.5f * Sc, Line2CY), 3.2f * Sc, St.Color);
				DrawTextC(Out, Layer + 4, Geo, TextX + 12.f * Sc, Line2CY, ExoUI::Ellipsize(St.Label, 10.5f * Sc, false, StateMaxW), 10.5f * Sc, St.Color, false);
				if (!St.Metric.IsEmpty())
				{
					DrawTextC(Out, Layer + 4, Geo, RightEdge, Line2CY, St.Metric, 10.5f * Sc, ExoUI::ColTextDim, true, 1.0f);
				}
			}
			// construction groups
			if (L.SideGroups.Num() > 0)
			{
				float GY = V.Y + static_cast<float>(FuncCount) * L.SideFuncStride - L.SideScroll;
				if (GY + L.SideGroupTitleH > V.Y - 1.f * Sc && GY < V.B() + 1.f * Sc)
				{
					if (FuncCount > 0)
					{
						ExoUI::DrawRect(Out, Layer + 2, Geo, FVector2D(V.X + 6.f * Sc, GY + 6.f * Sc), FVector2D(V.W - 12.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
					}
					ExoUI::DrawText(Out, Layer + 3, Geo, FVector2D(V.X + 10.f * Sc, GY + 13.f * Sc), FString::Printf(TEXT("%s · %d %s"), *EXOLOC("ПОСТРОЙКИ", "CONSTRUCTION"), GroupTotal, *EXOLOC("шт", "pcs")), 9.5f * Sc, ExoUI::ColTextFaint, true);
				}
				GY += L.SideGroupTitleH;
				for (int32 Gi = 0; Gi < L.SideGroups.Num(); ++Gi)
				{
					if (GY + L.SideGroupH >= V.Y - 1.f * Sc && GY <= V.B() + 1.f * Sc)
					{
						const FSideGroup& G = L.SideGroups[Gi];
						const FBPRect RowR(V.X, GY, V.W, L.SideGroupH);
						ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 8.f * Sc, FLinearColor(0.070f, 0.077f, 0.092f, 0.72f), WithA(ExoUI::ColBorder, 0.8f), 1.f * Sc);
						const FExoBlockInstance* Rep = S.Blocks.IsValidIndex(G.RepBlock) ? &S.Blocks[G.RepBlock] : nullptr;
						const FExoBlockDef* RepDef = Rep ? ExoBlocks::Find(Rep->DefId) : nullptr;
						if (RepDef)
						{
							ExoUI::DrawItemIcon(Out, Layer + 3, Geo, FVector2D(RowR.X + 21.f * Sc, RowR.Y + RowR.H * 0.5f), 24.f * Sc, RepDef->IconId, RepDef->Tint, 0.95f);
						}
						DrawTextC(Out, Layer + 3, Geo, RowR.X + 40.f * Sc, RowR.Y + RowR.H * 0.5f, FamilyLabel(G.Family), 11.5f * Sc, ExoUI::ColTextDim, false);
						DrawTextC(Out, Layer + 3, Geo, RowR.R() - 10.f * Sc, RowR.Y + RowR.H * 0.5f, FString::Printf(TEXT("×%d"), G.Count), 11.5f * Sc, ExoUI::ColText, true, 1.0f);
					}
					GY += L.SideGroupStride;
				}
			}
			Out.PopClip();

			// scroll indicator
			if (L.SideMaxScroll > 0.5f)
			{
				const float TrackX = V.R() - 2.f * Sc;
				const float ContentH = V.H + L.SideMaxScroll;
				const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 24.f * Sc, V.H);
				const float ThumbY = V.Y + (V.H - ThumbH) * (L.SideScroll / FMath::Max(L.SideMaxScroll, 1.f));
				ExoUI::DrawRounded(Out, Layer + 5, Geo, FVector2D(TrackX, V.Y), FVector2D(2.5f * Sc, V.H), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.06f));
				ExoUI::DrawRounded(Out, Layer + 6, Geo, FVector2D(TrackX, ThumbY), FVector2D(2.5f * Sc, ThumbH), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.26f));
			}
			(void)U;
		}

		// ------------------------------------------------------------------------------------------------------------
		// Tab 0: Overview
		// ------------------------------------------------------------------------------------------------------------
		void PaintSummaryCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FBPRect& R, const FString& Caption, FName IconId, const FLinearColor& IconCol) const
		{
			const float S = Layout.S;
			DrawCard(Out, Layer, Geo, S, R, FLinearColor(0.076f, 0.084f, 0.101f, 0.88f));
			ExoUI::DrawText(Out, Layer + 1, Geo, FVector2D(R.X + 18.f * S, R.Y + 15.f * S), Caption, 10.5f * S, ExoUI::ColTextFaint, true);
			// icon badge top right
			ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(R.R() - 50.f * S, R.Y + 14.f * S), FVector2D(32.f * S, 32.f * S), 9.f * S, WithA(IconCol, 0.12f), WithA(IconCol, 0.35f), 1.f * S);
			ExoUI::DrawIcon(Out, Layer + 2, Geo, FVector2D(R.R() - 34.f * S, R.Y + 30.f * S), 18.f * S, IconId, IconCol, 1.8f * S);
		}

		// ------------------------------------------------------------------------------------------------------------
		// Stage 5.4: «Динамика и плавучесть» (pilot seat / mobile bases) — reads the dynamic snapshot fields of the structure
		// ------------------------------------------------------------------------------------------------------------
		FString FmtKN(float Newtons) const
		{
			const float KN = Newtons / 1000.f;
			const float AbsKN = FMath::Abs(KN);
			const int32 Dec = AbsKN >= 100.f ? 0 : (AbsKN >= 10.f ? 1 : 2);
			return FString::Printf(TEXT("%s %s"), *FmtNum(KN, Dec), *EXOLOC("кН", "kN"));
		}

		FString FmtM3(float Cm3) const
		{
			return FString::Printf(TEXT("%s %s"), *FmtNum(Cm3 / 1000000.f, 2), *EXOLOC("м³", "m³"));
		}

		void PaintDynamicsCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FExoStructure& S, const FBPRect& R) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			const bool bDynamic = S.bDynamic || !S.bGrounded;
			const FLinearColor Fill = bDynamic ? FLinearColor(0.085f, 0.070f, 0.055f, 0.92f) : FLinearColor(0.066f, 0.078f, 0.096f, 0.90f);
			const FLinearColor BorderCol = bDynamic ? WithA(ExoUI::ColAccent, 0.62f) : WithA(ExoUI::ColBorderHi, 1.15f);
			ExoUI::DrawRounded(Out, Layer, Geo, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), 12.f * Sc, Fill, BorderCol, 1.2f * Sc);
			// title + status chip
			ExoUI::DrawText(Out, Layer + 1, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 14.f * Sc), EXOLOC("ДИНАМИКА И ПЛАВУЧЕСТЬ", "DYNAMICS & BUOYANCY"), 10.5f * Sc, ExoUI::ColTextFaint, true);
			{
				const FString ChipTxt = bDynamic
					? EXOLOC("Динамическая структура (не связана с землёй)", "Dynamic structure (not connected to ground)")
					: EXOLOC("Статическая структура (на земле)", "Static structure (grounded)");
				const float ChipW = static_cast<float>(ExoUI::MeasureText(ChipTxt, 11.f * Sc, true).X) + 40.f * Sc;
				const float ChipH = 26.f * Sc;
				const float ChipX = R.R() - 18.f * Sc - ChipW;
				const float ChipY = R.Y + 8.f * Sc;
				const FLinearColor ChipFill = bDynamic ? WithA(ExoUI::ColAccent, 0.22f) : WithA(ExoUI::ColGreen, 0.14f);
				const FLinearColor ChipBorder = bDynamic ? ExoUI::ColAccentLine : WithA(ExoUI::ColGreen, 0.55f);
				const FLinearColor ChipText = bDynamic ? ExoUI::ColAccentHi : ExoUI::ColGreen;
				ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(ChipX, ChipY), FVector2D(ChipW, ChipH), ChipH * 0.5f, ChipFill, ChipBorder, 1.2f * Sc);
				ExoUI::DrawCircle(Out, Layer + 2, Geo, FVector2D(ChipX + 15.f * Sc, ChipY + ChipH * 0.5f), 4.f * Sc, ChipText);
				DrawTextC(Out, Layer + 2, Geo, ChipX + 26.f * Sc, ChipY + ChipH * 0.5f, ChipTxt, 11.f * Sc, ChipText, true);
			}
			// four columns
			const float PadX = 18.f * Sc;
			const float ColGap = 16.f * Sc;
			const float ColW = (R.W - PadX * 2.f - ColGap * 3.f) / 4.f;
			const float ColTop = R.Y + 42.f * Sc;
			auto ColX = [&](int32 i) { return R.X + PadX + static_cast<float>(i) * (ColW + ColGap); };
			for (int32 i = 1; i < 4; ++i)
			{
				ExoUI::DrawRect(Out, Layer + 1, Geo, FVector2D(ColX(i) - ColGap * 0.5f - 0.5f * Sc, ColTop + 2.f * Sc), FVector2D(1.f * Sc, 104.f * Sc), WithA(ExoUI::ColBorder, 0.9f));
			}

			// ---- column 0: weight ----
			{
				const float X = ColX(0);
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(X, ColTop), EXOLOC("ВЕС", "WEIGHT"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 30.f * Sc, FmtKg(FMath::Max(0.f, S.TotalMassKg)), 25.f * Sc, S.TotalMassKg > 0.05f ? ExoUI::ColText : ExoUI::ColTextFaint, true);
				const FString Break = FString::Printf(TEXT("%s %s + %s %s"), *EXOLOC("блоки", "blocks"), *FmtKg(FMath::Max(0.f, S.BlockMassKg)), *EXOLOC("инвентари", "inventories"), *FmtKg(FMath::Max(0.f, S.InventoryMassKg)));
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(X, ColTop + 54.f * Sc), ExoUI::Ellipsize(Break, 11.f * Sc, false, ColW), 11.f * Sc, ExoUI::ColTextDim, false);
				// tiny stacked bar: blocks (orange) vs inventories (cyan)
				const FBPRect Bar(X, ColTop + 76.f * Sc, ColW, 7.f * Sc);
				const float BarRad = 3.5f * Sc;
				ExoUI::DrawRounded(Out, Layer + 2, Geo, FVector2D(Bar.X, Bar.Y), FVector2D(Bar.W, Bar.H), BarRad, FLinearColor(0.03f, 0.035f, 0.045f, 0.85f), WithA(ExoUI::ColBorder, 0.9f), 1.f * Sc);
				const float TotKg = FMath::Max(0.01f, FMath::Max(0.f, S.BlockMassKg) + FMath::Max(0.f, S.InventoryMassKg));
				const float BlkFrac = FMath::Clamp(FMath::Max(0.f, S.BlockMassKg) / TotKg, 0.f, 1.f);
				if (BlkFrac > 0.002f)
				{
					ExoUI::DrawRounded(Out, Layer + 3, Geo, FVector2D(Bar.X + 1.f * Sc, Bar.Y + 1.f * Sc), FVector2D(FMath::Max(4.f * Sc, (Bar.W - 2.f * Sc) * BlkFrac), Bar.H - 2.f * Sc), FMath::Max(1.f, BarRad - 1.f * Sc), ExoUI::ColStatOrange);
				}
				if (BlkFrac < 0.998f && S.InventoryMassKg > 0.005f)
				{
					const float InvX = Bar.X + 1.f * Sc + (Bar.W - 2.f * Sc) * BlkFrac;
					ExoUI::DrawRounded(Out, Layer + 3, Geo, FVector2D(InvX, Bar.Y + 1.f * Sc), FVector2D(FMath::Max(2.f * Sc, Bar.X + Bar.W - 1.f * Sc - InvX), Bar.H - 2.f * Sc), FMath::Max(1.f, BarRad - 1.f * Sc), ExoUI::ColCyan);
				}
				ExoUI::DrawCircle(Out, Layer + 3, Geo, FVector2D(X + 4.f * Sc, ColTop + 96.f * Sc), 3.f * Sc, ExoUI::ColStatOrange);
				DrawTextC(Out, Layer + 3, Geo, X + 12.f * Sc, ColTop + 96.f * Sc, EXOLOC("блоки", "blocks"), 9.5f * Sc, ExoUI::ColTextFaint, false);
				ExoUI::DrawCircle(Out, Layer + 3, Geo, FVector2D(X + 72.f * Sc, ColTop + 96.f * Sc), 3.f * Sc, ExoUI::ColCyan);
				DrawTextC(Out, Layer + 3, Geo, X + 80.f * Sc, ColTop + 96.f * Sc, EXOLOC("инвентари", "inventories"), 9.5f * Sc, ExoUI::ColTextFaint, false);
			}
			// ---- column 1: buoyancy ----
			{
				const float X = ColX(1);
				const float Frac = FMath::Clamp(S.SubmergedFraction, 0.f, 1.f);
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(X, ColTop), EXOLOC("ПЛАВУЧЕСТЬ", "BUOYANCY"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				const bool bAnyVol = S.BuoyancyVolumeCm3 > 1.f;
				const FLinearColor BigCol = Frac > 0.001f ? ExoUI::ColCyan : ExoUI::ColTextFaint;
				const float BigW = DrawTextC(Out, Layer + 2, Geo, X, ColTop + 30.f * Sc, bAnyVol ? FString::Printf(TEXT("%d%%"), FMath::RoundToInt(Frac * 100.f)) : FString(TEXT("—")), 25.f * Sc, BigCol, true);
				DrawTextC(Out, Layer + 2, Geo, X + (bAnyVol ? BigW + 12.f * Sc : 0.f), ColTop + 34.f * Sc, FString::Printf(TEXT("%s / %s"), *FmtM3(FMath::Max(0.f, S.SubmergedVolumeCm3)), *FmtM3(FMath::Max(0.f, S.BuoyancyVolumeCm3))), 11.5f * Sc, ExoUI::ColText, true);
				const FBPRect Bar(X, ColTop + 62.f * Sc, ColW, 10.f * Sc);
				ExoUI::DrawRounded(Out, Layer + 2, Geo, FVector2D(Bar.X, Bar.Y), FVector2D(Bar.W, Bar.H), 5.f * Sc, FLinearColor(0.03f, 0.035f, 0.045f, 0.85f), WithA(ExoUI::ColBorder, 0.9f), 1.f * Sc);
				const float FW = (Bar.W - 2.f * Sc) * Frac;
				if (FW > 0.5f)
				{
					ExoUI::DrawRounded(Out, Layer + 3, Geo, FVector2D(Bar.X + 1.f * Sc, Bar.Y + 1.f * Sc), FVector2D(FMath::Max(FW, Bar.H - 2.f * Sc), Bar.H - 2.f * Sc), FMath::Max(1.f, 4.f * Sc), ExoUI::ColCyan);
				}
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 88.f * Sc, EXOLOC("Погружённый объём / полный объём корпуса", "Submerged volume / full hull volume"), 9.5f * Sc, ExoUI::ColTextFaint, false);
			}
			// ---- column 2: forces ----
			{
				const float X = ColX(2);
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(X, ColTop), EXOLOC("СИЛЫ", "FORCES"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 24.f * Sc, FString::Printf(TEXT("%s: %s"), *EXOLOC("Архимед", "Buoyancy"), *FmtKN(FMath::Max(0.f, S.BuoyancyForceN))), 12.f * Sc, ExoUI::ColCyan, true);
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 44.f * Sc, FString::Printf(TEXT("%s: %s"), *EXOLOC("Тяжесть", "Gravity"), *FmtKN(FMath::Max(0.f, S.GravityForceN))), 12.f * Sc, ExoUI::ColTextDim, true);
				// balance (net force): + up (green) / - down (red), with arrow and wording
				const float Net = S.NetForceN;
				const FLinearColor NetCol = Net > 50.f ? ExoUI::ColGreen : (Net < -50.f ? ExoUI::ColRed : ExoUI::ColTextDim);
				const FString Dir = Net > 50.f ? EXOLOC("вверх", "up") : (Net < -50.f ? EXOLOC("вниз", "down") : EXOLOC("равновесие", "balanced"));
				const FString Arrow = Net > 50.f ? FString(TEXT("↑")) : (Net < -50.f ? FString(TEXT("↓")) : FString(TEXT("↔")));
				const FString Signed = FString::Printf(TEXT("%s%s %s"), Net > 50.f ? TEXT("+") : (Net < -50.f ? TEXT("-") : TEXT("")), *FmtKN(FMath::Abs(Net)), *Arrow);
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 68.f * Sc, FString::Printf(TEXT("%s: %s"), *EXOLOC("Баланс", "Balance"), *Signed), 14.f * Sc, NetCol, true);
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 88.f * Sc, Dir, 10.f * Sc, NetCol, false);
			}
			// ---- column 3: center of mass / counts ----
			{
				const float X = ColX(3);
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(X, ColTop), EXOLOC("ЦЕНТР МАСС", "CENTER OF MASS"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				const FVector& Com = S.CenterOfMassLocalCm;
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 27.f * Sc, FString::Printf(TEXT("X %s · Y %s · Z %s %s"), *FmtNum(static_cast<float>(Com.X), 1), *FmtNum(static_cast<float>(Com.Y), 1), *FmtNum(static_cast<float>(Com.Z), 1), *EXOLOC("см", "cm")), 12.5f * Sc, ExoUI::ColText, true);
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 48.f * Sc, EXOLOC("Локальные координаты структуры", "Structure-local coordinates"), 9.5f * Sc, ExoUI::ColTextFaint, false);
				DrawTextC(Out, Layer + 2, Geo, X, ColTop + 70.f * Sc, FString::Printf(TEXT("%s: %d · %s: %d"), *EXOLOC("Блоков", "Blocks"), L.Summary.BlockCount, *EXOLOC("Машин", "Machines"), L.Summary.MachineCount), 11.5f * Sc, ExoUI::ColTextDim, true);
			}

			// ---- hints line ----
			ExoUI::DrawRect(Out, Layer + 1, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 156.f * Sc), FVector2D(R.W - 36.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
			DrawTextC(Out, Layer + 2, Geo, R.X + 18.f * Sc, R.Y + 174.f * Sc,
				ExoUI::Ellipsize(EXOLOC("Плавучесть считается по каждому блоку и центру масс; движители (колёса, гусеницы, ноги) — в следующих обновлениях", "Buoyancy is computed per block and centre of mass; movers (wheels, tracks, legs) arrive in upcoming updates"), 10.5f * Sc, false, R.W - 36.f * Sc),
				10.5f * Sc, ExoUI::ColTextFaint, false);
		}

		void PaintOverview(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			const FExoBaseSummary& Sum = L.Summary;
			const int32 L0 = Base;

			// ---- Stage 5.4 pilot seat mode: «Динамика и плавучесть» card block first (top of the Overview tab) ----
			if (L.bPilot)
			{
				PaintDynamicsCard(Out, L0 + 2, Geo, S, L.DynCard);
			}

			// ---- card 0: inventory weight ----
			{
				const FBPRect& R = L.Card[0];
				PaintSummaryCard(Out, L0 + 2, Geo, R, EXOLOC("ВЕС ИНВЕНТАРЕЙ БАЗЫ", "BASE INVENTORY WEIGHT"), FName(TEXT("bag")), ExoUI::ColStatOrange);
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 44.f * Sc), FmtKg(Sum.TotalItemsMassKg), 30.f * Sc, ExoUI::ColText, true);
				const FString Sub = FString::Printf(TEXT("%d %s · %d %s"), Sum.TotalItemCount, *EXOLOC("шт", "pcs"), L.Storages.Num(), *EXOLOC("хранилищ", "storages"));
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 98.f * Sc), ExoUI::Ellipsize(Sub, 12.f * Sc, false, R.W - 36.f * Sc), 12.f * Sc, ExoUI::ColTextDim, false);
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 118.f * Sc), EXOLOC("Суммарная масса предметов в контейнерах и машинах", "Total mass of items in containers and machines"), 10.f * Sc, ExoUI::ColTextFaint, false);
			}
			// ---- card 1: stored energy ----
			{
				const FBPRect& R = L.Card[1];
				PaintSummaryCard(Out, L0 + 2, Geo, R, EXOLOC("НАКОПЛЕННАЯ ЭНЕРГИЯ", "STORED ENERGY"), FName(TEXT("bolt")), ExoUI::ColAccent);
				const float Frac = Sum.CapacityWh > 0.01f ? FMath::Clamp(Sum.StoredWh / Sum.CapacityWh, 0.f, 1.f) : 0.f;
				const FString Big = Sum.CapacityWh > 0.01f ? FString::Printf(TEXT("%d%%"), FMath::RoundToInt(Frac * 100.f)) : FString(TEXT("—"));
				const float BigW = DrawTextC(Out, L0 + 3, Geo, R.X + 18.f * Sc, R.Y + 64.f * Sc, Big, 30.f * Sc, ExoUI::ColAccentHi, true);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 18.f * Sc, R.Y + 60.f * Sc, FString::Printf(TEXT("%s / %s"), *FmtWh(Sum.StoredWh), *FmtWh(Sum.CapacityWh)), 13.f * Sc, ExoUI::ColText, true, 1.0f);
				DrawBar(Out, L0 + 3, Geo, Sc, FBPRect(R.X + 18.f * Sc, R.Y + 96.f * Sc, R.W - 36.f * Sc, 10.f * Sc), Frac, ExoUI::ColAccent);
				const FString Sub = Sum.CapacityWh > 0.01f ? EXOLOC("Заряд аккумуляторов базы", "Charge of the base batteries") : EXOLOC("В базе нет аккумуляторов", "No batteries in this base");
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 118.f * Sc), ExoUI::Ellipsize(Sub, 10.f * Sc, false, R.W - 36.f * Sc), 10.f * Sc, ExoUI::ColTextFaint, false);
				(void)BigW;
			}
			// ---- card 2: blocks ----
			{
				const FBPRect& R = L.Card[2];
				PaintSummaryCard(Out, L0 + 2, Geo, R, EXOLOC("БЛОКОВ БАЗЫ", "BASE BLOCKS"), FName(TEXT("grid")), ExoUI::ColCyan);
				DrawTextC(Out, L0 + 3, Geo, R.X + 18.f * Sc, R.Y + 66.f * Sc, FString::FromInt(Sum.BlockCount), 34.f * Sc, ExoUI::ColText, true);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 18.f * Sc, R.Y + 58.f * Sc, FString::Printf(TEXT("%s: %d"), *EXOLOC("функциональных", "functional"), Sum.FunctionalBlockCount), 12.f * Sc, ExoUI::ColTextDim, false, 1.0f);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 18.f * Sc, R.Y + 78.f * Sc, FString::Printf(TEXT("%s: %d"), *EXOLOC("машин", "machines"), Sum.MachineCount), 12.f * Sc, ExoUI::ColTextDim, false, 1.0f);
				const FString GridTxt = S.GridKind == 0 ? EXOLOC("Сетка 1 м", "1 m grid") : EXOLOC("Сетка 0.25 м", "0.25 m grid");
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 118.f * Sc), FString::Printf(TEXT("%s #%d · %s"), *EXOLOC("Структура", "Structure"), S.Id, *GridTxt), 10.f * Sc, ExoUI::ColTextFaint, false);
			}
			// ---- card 3: power balance ----
			{
				const FBPRect& R = L.Card[3];
				PaintSummaryCard(Out, L0 + 2, Geo, R, EXOLOC("ЭНЕРГОБАЛАНС", "POWER BALANCE"), FName(TEXT("bolt")), ExoUI::ColGreen);
				const FLinearColor BalCol = Sum.BalanceW < -0.5f ? ExoUI::ColRed : (Sum.BalanceW > 0.5f ? ExoUI::ColGreen : ExoUI::ColTextDim);
				DrawTextC(Out, L0 + 3, Geo, R.X + 18.f * Sc, R.Y + 62.f * Sc, SignedW(Sum.BalanceW), 28.f * Sc, BalCol, true);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 18.f * Sc, R.Y + 52.f * Sc, FString::Printf(TEXT("%s: %s"), *EXOLOC("Генерация", "Generation"), *FmtW(Sum.TotalGenW)), 12.f * Sc, ExoUI::ColGreen, true, 1.0f);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 18.f * Sc, R.Y + 74.f * Sc, FString::Printf(TEXT("%s: %s"), *EXOLOC("Потребление", "Consumption"), *FmtW(Sum.TotalUseW)), 12.f * Sc, ExoUI::ColText, true, 1.0f);
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 98.f * Sc), EXOLOC("Генерация минус потребление сети базы", "Base grid generation minus consumption"), 10.f * Sc, ExoUI::ColTextFaint, false);
			}
			// ---- card 4: storages ----
			{
				const FBPRect& R = L.Card[4];
				PaintSummaryCard(Out, L0 + 2, Geo, R, EXOLOC("ХРАНИЛИЩА", "STORAGES"), FName(TEXT("cube")), ExoUI::ColStatOrange);
				DrawTextC(Out, L0 + 3, Geo, R.X + 18.f * Sc, R.Y + 62.f * Sc, FString::FromInt(L.Storages.Num()), 28.f * Sc, ExoUI::ColText, true);
				DrawTextC(Out, L0 + 3, Geo, R.X + 60.f * Sc, R.Y + 64.f * Sc, EXOLOC("блоков с ячейками", "blocks with slots"), 11.f * Sc, ExoUI::ColTextFaint, false);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 18.f * Sc, R.Y + 52.f * Sc, FString::Printf(TEXT("%s: %d / %d"), *EXOLOC("Занято слотов", "Used slots"), L.UsedStorageSlots, L.TotalStorageSlots), 12.f * Sc, ExoUI::ColText, true, 1.0f);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 18.f * Sc, R.Y + 74.f * Sc, FString::Printf(TEXT("%s: %d %s"), *EXOLOC("Предметов", "Items"), Sum.TotalItemCount, *EXOLOC("шт", "pcs")), 12.f * Sc, ExoUI::ColTextDim, false, 1.0f);
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.Y + 98.f * Sc), EXOLOC("Контейнеры, входы и выходы машин", "Containers, machine inputs and outputs"), 10.f * Sc, ExoUI::ColTextFaint, false);
			}

			// ---- respawn panel ----
			{
				const FBPRect& R = L.RespawnPanel;
				DrawCard(Out, L0 + 2, Geo, Sc, R, FLinearColor(0.074f, 0.081f, 0.097f, 0.86f));
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 20.f * Sc, R.Y + 16.f * Sc), EXOLOC("ТОЧКА ВОЗРОЖДЕНИЯ", "RESPAWN POINT"), 10.5f * Sc, ExoUI::ColTextFaint, true);
				const FBPRect& Btn = L.RespawnBtn;
				if (!Sum.bHasRespawnPoint)
				{
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 20.f * Sc, R.Y + 42.f * Sc), EXOLOC("Точка возрождения не задана", "No respawn point set"), 17.f * Sc, ExoUI::ColText, true);
					TArray<FString> Lines;
					WrapText(EXOLOC("Добавьте точку возрождения — после гибели игроки с доступом к базе смогут возрождаться рядом с ней.", "Add a respawn point so players with access to this base can respawn next to it after dying."),
						12.f * Sc, false, R.W - 40.f * Sc, 3, Lines);
					float TY = R.Y + 72.f * Sc;
					for (const FString& Line : Lines)
					{
						ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 20.f * Sc, TY), Line, 12.f * Sc, ExoUI::ColTextDim, false);
						TY += 16.f * Sc;
					}
					// big orange button «Добавить точку возрождения»
					const bool bEnabled = L.bCanUse;
					const bool bHover = bEnabled && bMouseInside && Btn.Contains(LastMousePos);
					if (bEnabled)
					{
						ExoUI::DrawShadow(Out, L0 + 3, Geo, FVector2D(Btn.X, Btn.Y), FVector2D(Btn.W, Btn.H), 12.f * Sc, 8.f * Sc, bHover ? 0.36f : 0.24f);
					}
					ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(Btn.X, Btn.Y), FVector2D(Btn.W, Btn.H), 12.f * Sc,
						bEnabled ? (bHover ? ExoUI::ColAccentHi : ExoUI::ColAccent) : FLinearColor(0.14f, 0.145f, 0.16f, 0.85f),
						bEnabled ? ExoUI::ColAccentHi : ExoUI::ColBorder, 1.2f * Sc);
					const FLinearColor TxtCol = bEnabled ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : ExoUI::ColTextFaint;
					const FString BtnTxt = EXOLOC("Добавить точку возрождения", "Add respawn point");
					const float TW = static_cast<float>(ExoUI::MeasureText(BtnTxt, 14.f * Sc, true).X);
					const float GX = Btn.X + (Btn.W - (TW + 24.f * Sc)) * 0.5f;
					ExoUI::DrawIcon(Out, L0 + 5, Geo, FVector2D(GX + 8.f * Sc, Btn.Center().Y), 15.f * Sc, FName(TEXT("plus")), TxtCol, 2.2f * Sc);
					DrawTextC(Out, L0 + 5, Geo, GX + 24.f * Sc, Btn.Center().Y, BtnTxt, 14.f * Sc, TxtCol, true);
				}
				else
				{
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 20.f * Sc, R.Y + 42.f * Sc), EXOLOC("Точка возрождения активна", "Respawn point is active"), 17.f * Sc, ExoUI::ColGreen, true);
					const FVector& Loc = Sum.RespawnLocationCm;
					const FString CoordTxt = FString::Printf(TEXT("X: %s %s · Y: %s %s · Z: %s %s"), *FmtNum(static_cast<float>(Loc.X) / 100.f, 1), *EXOLOC("м", "m"),
						*FmtNum(static_cast<float>(Loc.Y) / 100.f, 1), *EXOLOC("м", "m"), *FmtNum(static_cast<float>(Loc.Z) / 100.f, 1), *EXOLOC("м", "m"));
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 20.f * Sc, R.Y + 74.f * Sc), ExoUI::Ellipsize(CoordTxt, 14.f * Sc, true, R.W - 40.f * Sc), 14.f * Sc, ExoUI::ColText, true);
					TArray<FString> Lines;
					WrapText(EXOLOC("После гибели игроки смогут выбрать эту базу на экране возрождения.", "After dying, players can pick this base on the respawn screen."),
						12.f * Sc, false, R.W - 40.f * Sc, 2, Lines);
					float TY = R.Y + 98.f * Sc;
					for (const FString& Line : Lines)
					{
						ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 20.f * Sc, TY), Line, 12.f * Sc, ExoUI::ColTextDim, false);
						TY += 16.f * Sc;
					}
					const bool bEnabled = L.bCanUse;
					const bool bHover = bEnabled && bMouseInside && Btn.Contains(LastMousePos);
					ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(Btn.X, Btn.Y), FVector2D(Btn.W, Btn.H), 12.f * Sc,
						bHover ? FLinearColor(0.93f, 0.27f, 0.27f, 0.24f) : ExoUI::ColSlot,
						bEnabled ? (bHover ? ExoUI::ColRed : WithA(ExoUI::ColRed, 0.65f)) : ExoUI::ColBorder, 1.3f * Sc);
					const FLinearColor TxtCol = !bEnabled ? ExoUI::ColTextFaint : (bHover ? FLinearColor(1.f, 0.78f, 0.74f, 1.f) : FLinearColor(0.96f, 0.62f, 0.58f, 1.f));
					const FString BtnTxt = EXOLOC("Удалить точку возрождения", "Remove respawn point");
					const float TW = static_cast<float>(ExoUI::MeasureText(BtnTxt, 14.f * Sc, true).X);
					const float GX = Btn.X + (Btn.W - (TW + 24.f * Sc)) * 0.5f;
					ExoUI::DrawIcon(Out, L0 + 5, Geo, FVector2D(GX + 8.f * Sc, Btn.Center().Y), 15.f * Sc, FName(TEXT("trash")), TxtCol, 1.9f * Sc);
					DrawTextC(Out, L0 + 5, Geo, GX + 24.f * Sc, Btn.Center().Y, BtnTxt, 14.f * Sc, TxtCol, true);
				}
				if (!L.bCanUse)
				{
					// Read-only marker on the panel's caption row (kept clear of the respawn button even when the pilot-mode
					// layout compresses the respawn panel).
					DrawTextC(Out, L0 + 5, Geo, R.R() - 18.f * Sc, R.Y + 20.f * Sc, EXOLOC("Только просмотр", "Read-only"), 10.f * Sc, ExoUI::ColStatOrange, true, 1.0f);
				}
			}

			// ---- info panel (structure / rights) ----
			{
				const FBPRect& R = L.InfoPanel;
				DrawCard(Out, L0 + 2, Geo, Sc, R, FLinearColor(0.074f, 0.081f, 0.097f, 0.86f));
				const float IX = R.X + 20.f * Sc;
				const float IR = R.R() - 20.f * Sc;
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(IX, R.Y + 16.f * Sc), EXOLOC("СВОДКА ПО БАЗЕ", "BASE SUMMARY"), 10.5f * Sc, ExoUI::ColTextFaint, true);
				const FString OwnerTxt = L.bIsOwner ? EXOLOC("Вы", "You") : PlayerLabel(Sum.OwnerPlayerId);
				FString RightsTxt;
				if (L.bIsOwner) { RightsTxt = EXOLOC("Владелец — полный доступ", "Owner — full access"); }
				else if (L.bCanUse && L.bCanBuild) { RightsTxt = EXOLOC("Использование + стройка ±50 м", "Use + build ±50 m"); }
				else if (L.bCanUse) { RightsTxt = EXOLOC("Использование блоков", "Use blocks"); }
				else if (L.bCanBuild) { RightsTxt = EXOLOC("Стройка ±50 м", "Build ±50 m"); }
				else { RightsTxt = EXOLOC("Только просмотр", "Read-only"); }
				const FLinearColor RightsCol = L.bIsOwner ? ExoUI::ColAccentHi : ((L.bCanUse || L.bCanBuild) ? ExoUI::ColGreen : ExoUI::ColStatOrange);
				float RowY = R.Y + 48.f * Sc;
				const float Step = FMath::Clamp((R.H - 62.f * Sc) / 6.f, 22.f * Sc, 32.f * Sc);
				DrawInfoRow(Out, L0 + 3, Geo, Sc, IX, IR, RowY, EXOLOC("Структура", "Structure"), FString::Printf(TEXT("#%d"), S.Id), ExoUI::ColText);
				RowY += Step;
				DrawInfoRow(Out, L0 + 3, Geo, Sc, IX, IR, RowY, EXOLOC("Владелец", "Owner"), OwnerTxt, L.bIsOwner ? ExoUI::ColAccentHi : ExoUI::ColText);
				RowY += Step;
				DrawInfoRow(Out, L0 + 3, Geo, Sc, IX, IR, RowY, EXOLOC("Режим доступа", "Access mode"), AccessModeLabel(S.AccessMode), ExoUI::ColText);
				RowY += Step;
				DrawInfoRow(Out, L0 + 3, Geo, Sc, IX, IR, RowY, EXOLOC("Ваши права", "Your rights"), RightsTxt, RightsCol);
				RowY += Step;
				DrawInfoRow(Out, L0 + 3, Geo, Sc, IX, IR, RowY, EXOLOC("Точка возрождения", "Respawn point"), Sum.bHasRespawnPoint ? EXOLOC("Активна", "Active") : EXOLOC("Не задана", "Not set"),
					Sum.bHasRespawnPoint ? ExoUI::ColGreen : ExoUI::ColTextDim);
				RowY += Step;
				DrawInfoRow(Out, L0 + 3, Geo, Sc, IX, IR, RowY, EXOLOC("Игроков с доступом", "Players with access"),
					FString::Printf(TEXT("%s: %d · %s: %d"), *EXOLOC("исп.", "use"), Sum.AllowedUsePlayers.Num(), *EXOLOC("стройка", "build"), Sum.AllowedBuildPlayers.Num()), ExoUI::ColTextDim, false);
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Tab 1: Component crafting
		// ------------------------------------------------------------------------------------------------------------
		void PaintCraft(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			const int32 L0 = Base;

			// ---- assemblers summary strip ----
			{
				const FBPRect& R = L.MachineCard;
				DrawCard(Out, L0 + 2, Geo, Sc, R, FLinearColor(0.070f, 0.077f, 0.092f, 0.86f));
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 16.f * Sc, R.Y + 12.f * Sc), EXOLOC("СБОРЩИКИ БАЗЫ", "BASE ASSEMBLERS"), 10.5f * Sc, ExoUI::ColTextFaint, true);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 16.f * Sc, R.Y + 20.f * Sc,
					FString::Printf(TEXT("%s: %d · %s: %d"), *EXOLOC("Обычных", "Regular"), L.NumRegularAsm, *EXOLOC("Продвинутых", "Advanced"), L.NumAdvancedAsm), 11.f * Sc, ExoUI::ColTextDim, false, 1.0f);
				const FBPRect& V = L.MachineView;
				Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));
				if (L.Assemblers.Num() == 0)
				{
					DrawTextC(Out, L0 + 4, Geo, V.X + V.W * 0.5f, V.Center().Y, EXOLOC("В базе нет сборщиков — постройте сборщик или продвинутый сборщик", "No assemblers in this base — build an assembler or an advanced assembler"), 12.f * Sc, ExoUI::ColStatOrange, false, 0.5f);
				}
				for (int32 i = 0; i < L.Assemblers.Num(); ++i)
				{
					const int32 BlockIdx = L.Assemblers[i];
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
					const FBPRect RowR(V.X, V.Y + static_cast<float>(i) * L.MachineRowStride - L.MachineScroll, V.W, L.MachineRowH);
					if (RowR.B() < V.Y - 1.f * Sc || RowR.Y > V.B() + 1.f * Sc)
					{
						continue;
					}
					const bool bAdv = Def->Family == EExoBlockFamily::AssemblerAdvanced;
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 9.f * Sc,
						bAdv ? FLinearColor(0.070f, 0.092f, 0.118f, 0.94f) : FLinearColor(0.088f, 0.094f, 0.110f, 0.90f),
						bAdv ? WithA(ExoUI::ColCyan, 0.35f) : ExoUI::ColBorder, 1.f * Sc);
					const float CY = RowR.Center().Y;
					ExoUI::DrawItemIcon(Out, L0 + 5, Geo, FVector2D(RowR.X + 26.f * Sc, CY), 30.f * Sc, Def->IconId, Def->Tint, 1.f);
					const FPBState St = PBStateOfBlock(S, BlockIdx);
					// name + family chip
					float TX = RowR.X + 50.f * Sc;
					const FString Name = FString::Printf(TEXT("%s #%d"), *ExoBlocks::DisplayName(Def->Id), BlockIdx);
					TX += DrawTextC(Out, L0 + 5, Geo, TX, CY, ExoUI::Ellipsize(Name, 12.5f * Sc, true, 190.f * Sc), 12.5f * Sc, ExoUI::ColText, true) + 8.f * Sc;
					if (bAdv)
					{
						TX += DrawPill(Out, L0 + 5, Geo, TX, CY, EXOLOC("Продвинутый", "Advanced"), 9.f * Sc, WithA(ExoUI::ColCyan, 0.20f), WithA(ExoUI::ColCyan, 0.60f), ExoUI::ColCyan, 7.f * Sc) + 10.f * Sc;
					}
					// state dot + label
					TX += 4.f * Sc;
					ExoUI::DrawCircle(Out, L0 + 5, Geo, FVector2D(TX + 3.5f * Sc, CY), 3.4f * Sc, St.Color);
					TX += 13.f * Sc;
					TX += DrawTextC(Out, L0 + 5, Geo, TX, CY, St.Label, 11.5f * Sc, St.Color, false) + 14.f * Sc;
					// current recipe + progress bar
					const FExoMachineRecipe* CurR = B.CurrentRecipe.IsNone() ? nullptr : ExoIndustry::FindRecipe(B.CurrentRecipe);
					const float Prog = (B.ProgressTotal > 0.001f) ? FMath::Clamp(B.ProgressSeconds / B.ProgressTotal, 0.f, 1.f) : 0.f;
					const float QueueW = 150.f * Sc;
					const float BarW = FMath::Min(190.f * Sc, FMath::Max(40.f * Sc, RowR.R() - QueueW - TX - 10.f * Sc));
					const FString CurTxt = CurR ? FString::Printf(TEXT("%s  %d%%"), *ExoIndustry::RecipeName(*CurR), FMath::RoundToInt(Prog * 100.f)) : EXOLOC("Нет активного рецепта", "No active recipe");
					ExoUI::DrawText(Out, L0 + 5, Geo, FVector2D(TX, RowR.Y + 7.f * Sc), ExoUI::Ellipsize(CurTxt, 11.f * Sc, false, BarW), 11.f * Sc, CurR ? ExoUI::ColText : ExoUI::ColTextFaint, false);
					DrawBar(Out, L0 + 5, Geo, Sc, FBPRect(TX, RowR.Y + 27.f * Sc, BarW, 8.f * Sc), CurR ? Prog : 0.f, B.MachineState == EExoMachineState::Working ? ExoUI::ColAccent : FLinearColor(0.50f, 0.38f, 0.24f, 1.f));
					// queue summary (right aligned)
					int32 QueueTotal = 0;
					FString QueueTxt;
					for (const FExoQueueItem& Q : B.Queue)
					{
						QueueTotal += FMath::Max(0, Q.Count);
						if (QueueTxt.Len() < 40)
						{
							const FExoMachineRecipe* QR = ExoIndustry::FindRecipe(Q.RecipeId);
							const FString QN = QR ? ExoIndustry::RecipeName(*QR) : Q.RecipeId.ToString();
							if (!QueueTxt.IsEmpty()) { QueueTxt += TEXT(", "); } QueueTxt += FString::Printf(TEXT("%s x%d"), *QN, Q.Count);
						}
					}
					const float QR = RowR.R() - 12.f * Sc;
					if (QueueTotal > 0)
					{
						DrawTextC(Out, L0 + 5, Geo, QR, RowR.Y + 15.f * Sc, FString::Printf(TEXT("%s: %d"), *EXOLOC("Очередь", "Queue"), QueueTotal), 11.5f * Sc, ExoUI::ColAccentHi, true, 1.0f);
						DrawTextC(Out, L0 + 5, Geo, QR, RowR.Y + 32.f * Sc, ExoUI::Ellipsize(QueueTxt, 10.f * Sc, false, QueueW), 10.f * Sc, ExoUI::ColTextDim, false, 1.0f);
					}
					else
					{
						DrawTextC(Out, L0 + 5, Geo, QR, CY, EXOLOC("Очередь пуста", "Queue empty"), 11.f * Sc, ExoUI::ColTextFaint, false, 1.0f);
					}
				}
				Out.PopClip();
				if (L.MachineMaxScroll > 0.5f)
				{
					const float TrackX = V.R() - 3.f * Sc;
					const float ContentH = V.H + L.MachineMaxScroll;
					const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 18.f * Sc, V.H);
					const float ThumbY = V.Y + (V.H - ThumbH) * (L.MachineScroll / FMath::Max(L.MachineMaxScroll, 1.f));
					ExoUI::DrawRounded(Out, L0 + 6, Geo, FVector2D(TrackX, V.Y), FVector2D(2.5f * Sc, V.H), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.06f));
					ExoUI::DrawRounded(Out, L0 + 7, Geo, FVector2D(TrackX, ThumbY), FVector2D(2.5f * Sc, ThumbH), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.26f));
				}
			}

			// ---- recipe list ----
			{
				const FBPRect& R = L.RecipeCard;
				DrawCard(Out, L0 + 2, Geo, Sc, R, FLinearColor(0.070f, 0.077f, 0.092f, 0.86f));
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 16.f * Sc, R.Y + 12.f * Sc), EXOLOC("КРАФТ КОМПОНЕНТОВ", "COMPONENT CRAFTING"), 10.5f * Sc, ExoUI::ColTextFaint, true);
				DrawTextC(Out, L0 + 3, Geo, R.R() - 16.f * Sc, R.Y + 20.f * Sc,
					EXOLOC("Ингредиенты: наличие в хранилищах базы · − / + добавляет рецепт в очередь сборщика", "Ingredients: available in base storages · − / + queues the recipe on an assembler"),
					10.5f * Sc, ExoUI::ColTextFaint, false, 1.0f);

				const FBPRect& V = L.RecipeView;
				Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));
				float Y = V.Y - L.CraftScroll;
				TArray<FExoCraftIngredient> Ings;
				for (int32 i = 0; i < L.CraftRows.Num(); ++i)
				{
					const FCraftRowItem& Row = L.CraftRows[i];
					const FExoMachineRecipe* Rec = Row.Recipe;
					if (Row.bHeader)
					{
						if (Y + L.CraftHeaderH >= V.Y - 2.f * Sc && Y <= V.B() + 2.f * Sc && Rec)
						{
							const bool bAdvGroup = ExoIndustry::IsAdvancedRecipe(*Rec);
							const FString HdrTxt = bAdvGroup
								? EXOLOC("ПРОДВИНУТЫЙ СБОРЩИК · РЕДКИЕ КОМПОНЕНТЫ", "ADVANCED ASSEMBLER · RARE COMPONENTS")
								: EXOLOC("ОБЫЧНЫЙ СБОРЩИК · СТАНДАРТНЫЕ КОМПОНЕНТЫ", "REGULAR ASSEMBLER · STANDARD COMPONENTS");
							const FLinearColor HdrCol = bAdvGroup ? ExoUI::ColCyan : ExoUI::ColStatOrange;
							ExoUI::DrawRect(Out, L0 + 4, Geo, FVector2D(V.X + 6.f * Sc, Y + 8.f * Sc), FVector2D(3.f * Sc, 12.f * Sc), HdrCol);
							DrawTextC(Out, L0 + 4, Geo, V.X + 16.f * Sc, Y + 14.f * Sc, HdrTxt, 10.f * Sc, HdrCol, true);
							const bool bAdvOk = L.NumAdvancedAsm > 0;
							const bool bCap = bAdvGroup ? bAdvOk : (L.NumRegularAsm + L.NumAdvancedAsm) > 0;
							DrawTextC(Out, L0 + 4, Geo, V.R() - 10.f * Sc, Y + 14.f * Sc,
								bCap ? FString::Printf(TEXT("%s: %d"), *EXOLOC("Доступно машин", "Machines available"), bAdvGroup ? L.NumAdvancedAsm : (L.NumRegularAsm + L.NumAdvancedAsm))
									: EXOLOC("Нет подходящего сборщика", "No suitable assembler"),
								10.f * Sc, bCap ? ExoUI::ColTextFaint : ExoUI::ColRed, false, 1.0f);
						}
						Y += L.CraftHeaderH;
						continue;
					}
					if (!Rec)
					{
						Y += L.CraftRowStride;
						continue;
					}
					const FBPRect RowR(V.X, Y, V.W, L.CraftRowH);
					if (RowR.B() >= V.Y - 2.f * Sc && RowR.Y <= V.B() + 2.f * Sc)
					{
						const bool bAdv = ExoIndustry::IsAdvancedRecipe(*Rec);
						const bool bCapable = IsRecipeCapable(*Rec);
						const int32 QCount = QueueCountForRecipe(*Rec);
						const bool bHover = bMouseInside && V.Contains(LastMousePos) && RowR.Contains(LastMousePos);
						ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 10.f * Sc,
							!bCapable ? FLinearColor(0.062f, 0.066f, 0.078f, 0.80f)
								: (bAdv ? FLinearColor(0.066f, 0.086f, 0.112f, 0.92f) : FLinearColor(0.086f, 0.093f, 0.110f, 0.90f)),
							!bCapable ? WithA(ExoUI::ColBorder, 0.6f) : (bAdv ? WithA(ExoUI::ColCyan, 0.30f) : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder)), 1.f * Sc);
						if (bAdv && bCapable)
						{
							ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(RowR.X + 0.5f * Sc, RowR.Y + 12.f * Sc), FVector2D(3.f * Sc, RowR.H - 24.f * Sc), 1.5f * Sc, ExoUI::ColCyan);
						}

						// output icon
						const FExoItemDef* OutDef = ExoItems::Find(Rec->OutputItem);
						const float IconA = bCapable ? 1.f : 0.45f;
						ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(RowR.X + 16.f * Sc, RowR.Y + 13.f * Sc), FVector2D(38.f * Sc, 38.f * Sc), 9.f * Sc,
							FLinearColor(0.10f, 0.11f, 0.13f, 0.9f * IconA), WithA(ExoUI::ColBorderHi, 0.8f * IconA), 1.f * Sc);
						ExoUI::DrawItemIcon(Out, L0 + 5, Geo, FVector2D(RowR.X + 35.f * Sc, RowR.Y + 32.f * Sc), 30.f * Sc, OutDef ? OutDef->IconId : FName(TEXT("misc")), OutDef ? OutDef->Tint : FLinearColor::White, IconA);

						// right side geometry: [+][−]   queue
						const float Btn = 30.f * Sc;
						const float PlusX = RowR.R() - 12.f * Sc - Btn;
						const float MinusX = PlusX - 6.f * Sc - Btn;
						const float QueueBlockR = MinusX - 8.f * Sc;
						const float QueueBlockW = 84.f * Sc;
						const float QueueBlockL = QueueBlockR - QueueBlockW;
						const float TextX = RowR.X + 62.f * Sc;
						const float TextMaxW = FMath::Max(60.f * Sc, QueueBlockL - 6.f * Sc - TextX);

						// name + rare badge + output count
						FString NameTxt = ExoIndustry::RecipeName(*Rec);
						if (Rec->OutputCount > 1)
						{
							NameTxt += FString::Printf(TEXT("  ×%d"), Rec->OutputCount);
						}
						const FLinearColor NameCol = bCapable ? ExoUI::ColText : ExoUI::ColTextFaint;
						const float NameW = DrawTextC(Out, L0 + 5, Geo, TextX, RowR.Y + 17.f * Sc, ExoUI::Ellipsize(NameTxt, 14.f * Sc, true, TextMaxW - (bAdv ? 62.f * Sc : 0.f)), 14.f * Sc, NameCol, true);
						if (bAdv)
						{
							DrawPill(Out, L0 + 5, Geo, TextX + FMath::Min(NameW + 8.f * Sc, TextMaxW - 58.f * Sc), RowR.Y + 17.f * Sc, EXOLOC("РЕДКИЙ", "RARE"), 8.5f * Sc,
								WithA(ExoUI::ColCyan, bCapable ? 0.22f : 0.10f), WithA(ExoUI::ColCyan, bCapable ? 0.65f : 0.25f), bCapable ? ExoUI::ColCyan : ExoUI::ColTextFaint, 6.f * Sc);
						}

						// ingredient chips: small icon + "Name ×have/need" (green enough / red missing)
						ExoIndustry::GetRecipeIngredients(*Rec, Ings);
						float IX = TextX;
						const float IngCY = RowR.Y + 43.f * Sc;
						const float IngRight = TextX + TextMaxW;
						for (int32 IngIdx = 0; IngIdx < Ings.Num(); ++IngIdx)
						{
							const FExoCraftIngredient& Ing = Ings[IngIdx];
							const int32 Need = FMath::Max(1, Ing.Count);
							const int32 Have = BaseCountOf(Ing.ItemId);
							const bool bEnough = Have >= Need;
							const FExoItemDef* IDef = ExoItems::Find(Ing.ItemId);
							const FString IngTxt = FString::Printf(TEXT("%s ×%d/%d"), *ExoItems::DisplayName(Ing.ItemId), Have, Need);
							const float TW = static_cast<float>(ExoUI::MeasureText(IngTxt, 11.f * Sc, false).X);
							const float ChipW = 18.f * Sc + 4.f * Sc + TW;
							if (IX + ChipW > IngRight + 2.f * Sc)
							{
								if (IX + 14.f * Sc < IngRight)
								{
									DrawTextC(Out, L0 + 5, Geo, IX, IngCY, TEXT("…"), 11.f * Sc, ExoUI::ColTextFaint, false);
								}
								break;
							}
							ExoUI::DrawItemIcon(Out, L0 + 5, Geo, FVector2D(IX + 9.f * Sc, IngCY), 17.f * Sc, IDef ? IDef->IconId : FName(TEXT("misc")), IDef ? IDef->Tint : FLinearColor::White, bCapable ? 1.f : 0.5f);
							DrawTextC(Out, L0 + 5, Geo, IX + 21.f * Sc, IngCY, IngTxt, 11.f * Sc, bCapable ? (bEnough ? ExoUI::ColGreen : ExoUI::ColRed) : ExoUI::ColTextFaint, bEnough && bCapable);
							IX += ChipW + 12.f * Sc;
						}

						// queue block: "В очереди" + "×N" (only when a capable assembler exists; otherwise the «Нет сборщика»
						// hint below uses the same column)
						if (bCapable)
						{
							DrawTextC(Out, L0 + 5, Geo, QueueBlockR, RowR.Y + 20.f * Sc, EXOLOC("В очереди", "Queued"), 9.5f * Sc, ExoUI::ColTextFaint, true, 1.0f);
							DrawTextC(Out, L0 + 5, Geo, QueueBlockR, RowR.Y + 41.f * Sc, QCount > 0 ? FString::Printf(TEXT("×%d"), QCount) : FString(TEXT("×0")), 17.f * Sc, QCount > 0 ? ExoUI::ColAccentHi : ExoUI::ColTextFaint, true, 1.0f);
						}

						// [−] [+] buttons (or «Нет сборщика»)
						if (bCapable)
						{
							for (int32 Bi = 0; Bi < 2; ++Bi)
							{
								const FBPRect BR(Bi == 0 ? MinusX : PlusX, RowR.Y + (RowR.H - Btn) * 0.5f, Btn, Btn);
								const bool bHov = bMouseInside && V.Contains(LastMousePos) && BR.Contains(LastMousePos);
								const bool bPlus = (Bi == 1);
								ExoUI::DrawRounded(Out, L0 + 5, Geo, FVector2D(BR.X, BR.Y), FVector2D(BR.W, BR.H), 8.f * Sc,
									bHov ? (bPlus ? ExoUI::ColAccent : ExoUI::ColSlotHi) : (bPlus ? FLinearColor(0.24f, 0.15f, 0.08f, 0.95f) : ExoUI::ColSlot),
									bHov ? (bPlus ? ExoUI::ColAccentHi : ExoUI::ColBorderHi) : (bPlus ? ExoUI::ColAccentLine : ExoUI::ColBorderHi), 1.2f * Sc);
								const FLinearColor SymCol = bHov ? (bPlus ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : ExoUI::ColText) : (bPlus ? ExoUI::ColAccentHi : ExoUI::ColText);
								const FVector2D BC = BR.Center();
								const float PA = 5.5f * Sc;
								ExoUI::DrawLine(Out, L0 + 6, Geo, FVector2D(BC.X - PA, BC.Y), FVector2D(BC.X + PA, BC.Y), SymCol, 2.3f * Sc);
								if (bPlus)
								{
									ExoUI::DrawLine(Out, L0 + 6, Geo, FVector2D(BC.X, BC.Y - PA), FVector2D(BC.X, BC.Y + PA), SymCol, 2.3f * Sc);
								}
							}
						}
						else
						{
							// disabled buttons + hint «Нет сборщика»
							for (int32 Bi = 0; Bi < 2; ++Bi)
							{
								const FBPRect BR(Bi == 0 ? MinusX : PlusX, RowR.Y + (RowR.H - Btn) * 0.5f, Btn, Btn);
								ExoUI::DrawRounded(Out, L0 + 5, Geo, FVector2D(BR.X, BR.Y), FVector2D(BR.W, BR.H), 8.f * Sc, FLinearColor(0.08f, 0.085f, 0.1f, 0.6f), WithA(ExoUI::ColBorder, 0.6f), 1.f * Sc);
								const FVector2D BC = BR.Center();
								const float PA = 5.5f * Sc;
								ExoUI::DrawLine(Out, L0 + 6, Geo, FVector2D(BC.X - PA, BC.Y), FVector2D(BC.X + PA, BC.Y), ExoUI::ColTextFaint, 2.1f * Sc);
								if (Bi == 1)
								{
									ExoUI::DrawLine(Out, L0 + 6, Geo, FVector2D(BC.X, BC.Y - PA), FVector2D(BC.X, BC.Y + PA), ExoUI::ColTextFaint, 2.1f * Sc);
								}
							}
							DrawTextC(Out, L0 + 5, Geo, QueueBlockR, RowR.Y + 31.f * Sc, EXOLOC("Нет сборщика", "No assembler"), 11.f * Sc, ExoUI::ColRed, true, 1.0f);
							DrawTextC(Out, L0 + 5, Geo, QueueBlockR, RowR.Y + 46.f * Sc, bAdv ? EXOLOC("нужен продвинутый", "advanced required") : EXOLOC("постройте сборщик", "build an assembler"), 9.f * Sc, ExoUI::ColTextFaint, false, 1.0f);
						}
					}
					Y += L.CraftRowStride;
				}
				Out.PopClip();
				if (L.CraftMaxScroll > 0.5f)
				{
					const float TrackX = V.R() - 3.f * Sc;
					const float ContentH = V.H + L.CraftMaxScroll;
					const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 28.f * Sc, V.H);
					const float ThumbY = V.Y + (V.H - ThumbH) * (L.CraftScroll / FMath::Max(L.CraftMaxScroll, 1.f));
					ExoUI::DrawRounded(Out, L0 + 6, Geo, FVector2D(TrackX, V.Y), FVector2D(2.5f * Sc, V.H), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.06f));
					ExoUI::DrawRounded(Out, L0 + 7, Geo, FVector2D(TrackX, ThumbY), FVector2D(2.5f * Sc, ThumbH), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.26f));
				}
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Tab 2: Inventories
		// ------------------------------------------------------------------------------------------------------------
		void PaintStorageCard(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FExoStructure& S, const FBPRect& Card, int32 Block, int32 InvKind, bool bIsA) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			DrawCard(Out, Layer, Geo, Sc, Card, FLinearColor(0.072f, 0.079f, 0.094f, 0.88f));
			const FLinearColor Accent = bIsA ? ExoUI::ColAccent : ExoUI::ColCyan;
			DrawTextC(Out, Layer + 1, Geo, Card.X + 16.f * Sc, Card.Y + 20.f * Sc, bIsA ? EXOLOC("ХРАНИЛИЩЕ A", "STORAGE A") : EXOLOC("ХРАНИЛИЩЕ B · ЦЕЛЬ", "STORAGE B · TARGET"), 10.f * Sc, Accent, true);
			if (Block == INDEX_NONE || !S.Blocks.IsValidIndex(Block))
			{
				DrawTextC(Out, Layer + 1, Geo, Card.Center().X, Card.Y + Card.H * 0.42f, bIsA ? EXOLOC("Выберите блок в списке слева", "Select a block in the sidebar") : EXOLOC("Цель B не выбрана", "Target B is not selected"),
					14.f * Sc, ExoUI::ColTextDim, false, 0.5f);
				if (!bIsA)
				{
					TArray<FString> Lines;
					WrapText(EXOLOC("Shift+ЛКМ или ПКМ по блоку слева — выбрать целевое хранилище B для перетаскивания предметов между хранилищами базы.", "Shift+LMB or RMB on a sidebar block to pick target storage B for dragging items between base storages."),
						11.f * Sc, false, Card.W - 56.f * Sc, 3, Lines);
					float TY = Card.Y + Card.H * 0.42f + 26.f * Sc;
					for (const FString& Line : Lines)
					{
						DrawTextC(Out, Layer + 1, Geo, Card.Center().X, TY, Line, 11.f * Sc, ExoUI::ColTextFaint, false, 0.5f);
						TY += 15.f * Sc;
					}
				}
				return;
			}
			const FExoBlockInstance& B = S.Blocks[Block];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (!Def)
			{
				return;
			}
			const TArray<FExoItemStack>& Arr = (InvKind == 1) ? B.OutputItems : B.InputItems;
			int32 Used = 0, ItemCount = 0;
			for (const FExoItemStack& It : Arr)
			{
				if (!It.IsEmpty()) { ++Used; ItemCount += It.Count; }
			}
			const float MassKg = ExoBase::StacksMassKg(Arr);
			// row 1: icon + block name + #idx + kind chip
			ExoUI::DrawItemIcon(Out, Layer + 2, Geo, FVector2D(Card.X + 28.f * Sc, Card.Y + 43.f * Sc), 26.f * Sc, Def->IconId, Def->Tint, 1.f);
			const float NameX = Card.X + 46.f * Sc;
			const float StatsW = 118.f * Sc;
			const FString Name = FString::Printf(TEXT("%s #%d"), *ExoBlocks::DisplayName(Def->Id), Block);
			const FString KindTxt = InvKindLabel(*Def, InvKind);
			const float PillW = static_cast<float>(ExoUI::MeasureText(KindTxt, 9.f * Sc, true).X) + 14.f * Sc;
			const float NameMaxW = FMath::Max(60.f * Sc, Card.W - 46.f * Sc - StatsW - 20.f * Sc - PillW - 10.f * Sc);
			const float NameW = DrawTextC(Out, Layer + 2, Geo, NameX, Card.Y + 43.f * Sc, ExoUI::Ellipsize(Name, 13.5f * Sc, true, NameMaxW), 13.5f * Sc, ExoUI::ColText, true);
			DrawPill(Out, Layer + 2, Geo, NameX + FMath::Min(NameW, NameMaxW) + 8.f * Sc, Card.Y + 43.f * Sc, KindTxt, 9.f * Sc,
				WithA(Accent, 0.16f), WithA(Accent, 0.55f), Accent, 7.f * Sc);
			// stats right: used slots + weight (on the B card leave room for the swap button at the top-right corner)
			const float StatsR = Card.R() - (bIsA ? 16.f : 46.f) * Sc;
			DrawTextC(Out, Layer + 2, Geo, StatsR, Card.Y + 34.f * Sc, FString::Printf(TEXT("%d / %d %s"), Used, Arr.Num(), *EXOLOC("слотов", "slots")), 11.f * Sc, ExoUI::ColTextDim, true, 1.0f);
			DrawTextC(Out, Layer + 2, Geo, StatsR, Card.Y + 50.f * Sc, FString::Printf(TEXT("%s · %d %s"), *FmtKg(MassKg), ItemCount, *EXOLOC("шт", "pcs")), 10.5f * Sc, ExoUI::ColTextFaint, false, 1.0f);
			ExoUI::DrawRect(Out, Layer + 2, Geo, FVector2D(Card.X + 14.f * Sc, Card.Y + 63.f * Sc), FVector2D(Card.W - 28.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));

			// grid caption under the slots
			const int32 Rows = FMath::DivideAndRoundUp(Arr.Num(), 8);
			const float GridTop = Card.Y + 72.f * Sc;
			const float GridBottom = GridTop + static_cast<float>(Rows) * L.StorageCell + static_cast<float>(FMath::Max(0, Rows - 1)) * L.StorageGap;
			if (Arr.Num() == 0)
			{
				DrawTextC(Out, Layer + 1, Geo, Card.Center().X, Card.Y + Card.H * 0.45f, EXOLOC("Нет ячеек", "No slots"), 12.f * Sc, ExoUI::ColTextDim, false, 0.5f);
			}
			TArray<FString> Lines;
			const FString Hint = bIsA
				? EXOLOC("Перетащите предмет в соседнее хранилище (B) или в инвентарь справа. Ctrl+ЛКМ — половина стопки.", "Drag an item to the neighbouring storage (B) or to the inventory on the right. Ctrl+LMB — half stack.")
				: EXOLOC("Цель для перетаскивания из A. Выбирается Shift+ЛКМ / ПКМ по блоку слева или кнопкой ⇄.", "Drop target for items dragged from A. Pick it with Shift+LMB / RMB on a sidebar block or the ⇄ button.");
			WrapText(Hint, 10.5f * Sc, false, Card.W - 36.f * Sc, 3, Lines);
			float TY = GridBottom + 14.f * Sc;
			for (const FString& Line : Lines)
			{
				ExoUI::DrawText(Out, Layer + 1, Geo, FVector2D(Card.X + 18.f * Sc, TY), Line, 10.5f * Sc, ExoUI::ColTextFaint, false);
				TY += 15.f * Sc;
			}
		}

		void PaintInventory(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			const int32 L0 = Base;

			// ---- machine details strip (input/output grids + queue + state of the selected machine) ----
			if (L.MachineStripBlock != INDEX_NONE && S.Blocks.IsValidIndex(L.MachineStripBlock))
			{
				const FBPRect& R = L.MachineStrip;
				const int32 BlockIdx = L.MachineStripBlock;
				const FExoBlockInstance& B = S.Blocks[BlockIdx];
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (Def)
				{
					const bool bAdv = Def->Family == EExoBlockFamily::AssemblerAdvanced;
					DrawCard(Out, L0 + 2, Geo, Sc, R, bAdv ? FLinearColor(0.060f, 0.082f, 0.108f, 0.92f) : FLinearColor(0.070f, 0.077f, 0.092f, 0.90f));
					if (bAdv)
					{
						ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(R.X + 18.f * Sc, R.B() - 2.f * Sc), FVector2D(R.W - 36.f * Sc, 2.f * Sc), 1.f * Sc, WithA(ExoUI::ColCyan, 0.50f));
					}
					const float CY = R.Center().Y;
					ExoUI::DrawItemIcon(Out, L0 + 3, Geo, FVector2D(R.X + 32.f * Sc, CY), 34.f * Sc, Def->IconId, Def->Tint, 1.f);
					const FPBState St = PBStateOfBlock(S, BlockIdx);
					float TX = R.X + 58.f * Sc;
					TX += DrawTextC(Out, L0 + 3, Geo, TX, CY, FString::Printf(TEXT("%s #%d"), *ExoBlocks::DisplayName(Def->Id), BlockIdx), 14.f * Sc, ExoUI::ColText, true) + 10.f * Sc;
					if (bAdv)
					{
						TX += DrawPill(Out, L0 + 3, Geo, TX, CY, EXOLOC("Продвинутый", "Advanced"), 9.f * Sc, WithA(ExoUI::ColCyan, 0.20f), WithA(ExoUI::ColCyan, 0.60f), ExoUI::ColCyan, 7.f * Sc) + 10.f * Sc;
					}
					ExoUI::DrawCircle(Out, L0 + 3, Geo, FVector2D(TX + 3.5f * Sc, CY), 3.6f * Sc, St.Color);
					TX += 13.f * Sc;
					TX += DrawTextC(Out, L0 + 3, Geo, TX, CY, St.Label, 12.f * Sc, St.Color, true) + 16.f * Sc;
					// current recipe + progress bar
					const FExoMachineRecipe* CurR = B.CurrentRecipe.IsNone() ? nullptr : ExoIndustry::FindRecipe(B.CurrentRecipe);
					const float Prog = (B.ProgressTotal > 0.001f) ? FMath::Clamp(B.ProgressSeconds / B.ProgressTotal, 0.f, 1.f) : 0.f;
					const float RightReserve = 300.f * Sc;
					const float BarW = FMath::Min(230.f * Sc, FMath::Max(50.f * Sc, R.R() - RightReserve - TX));
					const FString CurTxt = CurR ? FString::Printf(TEXT("%s  %d%%"), *ExoIndustry::RecipeName(*CurR), FMath::RoundToInt(Prog * 100.f)) : EXOLOC("Нет активного рецепта", "No active recipe");
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(TX, CY - 16.f * Sc), ExoUI::Ellipsize(CurTxt, 11.5f * Sc, true, BarW), 11.5f * Sc, CurR ? ExoUI::ColText : ExoUI::ColTextFaint, true);
					DrawBar(Out, L0 + 3, Geo, Sc, FBPRect(TX, CY + 4.f * Sc, BarW, 9.f * Sc), CurR ? Prog : 0.f, B.MachineState == EExoMachineState::Working ? ExoUI::ColAccent : FLinearColor(0.50f, 0.38f, 0.24f, 1.f));
					// queue + power
					int32 QTotal = 0;
					for (const FExoQueueItem& Q : B.Queue) { QTotal += FMath::Max(0, Q.Count); }
					const float RX = R.R() - 18.f * Sc;
					if (IsAssemblerDef(*Def))
					{
						DrawTextC(Out, L0 + 3, Geo, RX, CY - 9.f * Sc, FString::Printf(TEXT("%s: %d %s"), *EXOLOC("Очередь", "Queue"), QTotal, *EXOLOC("шт", "pcs")), 12.5f * Sc, QTotal > 0 ? ExoUI::ColAccentHi : ExoUI::ColTextDim, true, 1.0f);
					}
					const float UseW = B.MachineState == EExoMachineState::Working ? (B.InPowerW > 0.05f ? B.InPowerW : (B.RequestedPowerW > 0.f ? B.RequestedPowerW : Def->PowerUseW)) : 0.f;
					DrawTextC(Out, L0 + 3, Geo, RX, CY + 11.f * Sc, FString::Printf(TEXT("%s: %s / %s"), *EXOLOC("Питание", "Power"), *FmtW(UseW), *FmtW(Def->PowerUseW)), 11.f * Sc, ExoUI::ColTextDim, false, 1.0f);
				}
			}

			// ---- storage A / storage B / player inventory cards ----
			PaintStorageCard(Out, L0 + 2, Geo, S, L.CardA, L.SelA, L.SelAInv, true);
			PaintStorageCard(Out, L0 + 2, Geo, S, L.CardB, L.SelB, L.SelBInv, false);
			if (L.SelB != INDEX_NONE)
			{
				const bool bHover = bMouseInside && L.SwapBtn.Contains(LastMousePos);
				ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(L.SwapBtn.X, L.SwapBtn.Y), FVector2D(L.SwapBtn.W, L.SwapBtn.H), 7.f * Sc, bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHover ? ExoUI::ColCyan : ExoUI::ColBorderHi, 1.f * Sc);
				// swap arrows glyph (two opposite horizontal arrows)
				const FVector2D C = L.SwapBtn.Center();
				ExoUI::DrawLine(Out, L0 + 4, Geo, FVector2D(C.X - 7.f * Sc, C.Y - 3.f * Sc), FVector2D(C.X + 7.f * Sc, C.Y - 3.f * Sc), ExoUI::ColText, 1.7f * Sc);
				ExoUI::DrawLine(Out, L0 + 4, Geo, FVector2D(C.X + 7.f * Sc, C.Y - 3.f * Sc), FVector2D(C.X + 3.5f * Sc, C.Y - 6.2f * Sc), ExoUI::ColText, 1.7f * Sc);
				ExoUI::DrawLine(Out, L0 + 4, Geo, FVector2D(C.X - 7.f * Sc, C.Y + 3.f * Sc), FVector2D(C.X + 7.f * Sc, C.Y + 3.f * Sc), ExoUI::ColText, 1.7f * Sc);
				ExoUI::DrawLine(Out, L0 + 4, Geo, FVector2D(C.X - 7.f * Sc, C.Y + 3.f * Sc), FVector2D(C.X - 3.5f * Sc, C.Y + 6.2f * Sc), ExoUI::ColText, 1.7f * Sc);
			}

			// ---- player inventory card ----
			{
				const FBPRect& R = L.CardC;
				DrawCard(Out, L0 + 2, Geo, Sc, R, FLinearColor(0.072f, 0.079f, 0.094f, 0.88f));
				DrawTextC(Out, L0 + 3, Geo, R.X + 16.f * Sc, R.Y + 20.f * Sc, EXOLOC("ИНВЕНТАРЬ", "INVENTORY"), 10.f * Sc, ExoUI::ColStatOrange, true);
				if (const AExoPlayerController* PC = GetPC())
				{
					if (const UExoInventoryComponent* Inv = PC->GetInventory())
					{
						const TArray<FExoItemStack>& Slots = Inv->GetSlots();
						int32 Used = 0;
						for (const FExoItemStack& It : Slots) { if (!It.IsEmpty()) { ++Used; } }
						DrawTextC(Out, L0 + 3, Geo, R.R() - 16.f * Sc, R.Y + 20.f * Sc, FString::Printf(TEXT("%d / %d · %s"), Used, Slots.Num(), *FmtKg(Inv->GetTotalMassKg())), 10.5f * Sc, ExoUI::ColTextDim, true, 1.0f);
					}
				}
				ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(R.X + 14.f * Sc, R.Y + 42.f * Sc), FVector2D(R.W - 28.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
				ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(L.HotbarOrigin.X, L.HotbarOrigin.Y - 19.f * Sc), EXOLOC("ПАНЕЛЬ БЫСТРОГО ДОСТУПА", "HOTBAR"), 9.f * Sc, ExoUI::ColTextFaint, true);
				float TY = L.HotbarOrigin.Y + L.PlayerCell + 14.f * Sc;
				TArray<FString> Lines;
				WrapText(EXOLOC("Перетащите предмет на слот хранилища A/B, чтобы положить его, или в инвентарь, чтобы забрать. Ctrl+ЛКМ — половина стопки.", "Drag an item onto a storage A/B slot to store it, or into the inventory to take it out. Ctrl+LMB — half stack."),
					10.5f * Sc, false, R.W - 32.f * Sc, 5, Lines);
				for (const FString& Line : Lines)
				{
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 16.f * Sc, TY), Line, 10.5f * Sc, ExoUI::ColTextDim, false);
					TY += 14.f * Sc;
				}
				TY += 6.f * Sc;
				Lines.Reset();
				WrapText(EXOLOC("Между хранилищами базы: перетаскивание A → B (запрос MoveItemBetween).", "Between base storages: drag A → B (MoveItemBetween request)."),
					10.5f * Sc, false, R.W - 32.f * Sc, 3, Lines);
				for (const FString& Line : Lines)
				{
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(R.X + 16.f * Sc, TY), Line, 10.5f * Sc, ExoUI::ColTextFaint, false);
					TY += 14.f * Sc;
				}
			}

			// ---- slots (topmost inside the cards) ----
			for (const PBPSlotVis& V : L.Slots)
			{
				DrawSlot(Out, L0 + 7, Geo, V);
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Tab 3: Access
		// ------------------------------------------------------------------------------------------------------------
		void PaintAccess(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			const int32 L0 = Base;
			const FExoBaseSummary& Sum = L.Summary;
			const int32 LocalPid = GetLocalPlayerId();
			const FBPRect& R = L.AccessCard;
			DrawCard(Out, L0 + 2, Geo, Sc, R, FLinearColor(0.070f, 0.077f, 0.092f, 0.86f));
			const float Pad = 22.f * Sc;
			const float AX = R.X + Pad;
			const float AR = R.R() - Pad;

			// header + refresh
			ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(AX, R.Y + 15.f * Sc), EXOLOC("ДОСТУП К БАЗЕ", "BASE ACCESS"), 10.5f * Sc, ExoUI::ColTextFaint, true);
			{
				const FBPRect& RB = L.AccessRefreshBtn;
				const bool bHover = bMouseInside && RB.Contains(LastMousePos);
				ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(RB.X, RB.Y), FVector2D(RB.W, RB.H), 8.f * Sc, bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * Sc);
				ExoUI::DrawIcon(Out, L0 + 4, Geo, FVector2D(RB.X + 18.f * Sc, RB.Center().Y), 13.f * Sc, FName(TEXT("rotate")), bHover ? ExoUI::ColText : ExoUI::ColTextDim, 1.7f * Sc);
				DrawTextC(Out, L0 + 4, Geo, RB.X + 30.f * Sc, RB.Center().Y, EXOLOC("Обновить", "Refresh"), 11.f * Sc, bHover ? ExoUI::ColText : ExoUI::ColTextDim, true);
			}

			// access mode chips (owner can change; others see the active one highlighted read-only)
			{
				const float ModeLabelW = static_cast<float>(ExoUI::MeasureText(FString::Printf(TEXT("%s:"), *EXOLOC("Режим доступа", "Access mode")), 12.5f * Sc, true).X) + 12.f * Sc;
				const float BtnCY = L.ModeBtns[0].Center().Y;
				DrawTextC(Out, L0 + 3, Geo, AX, BtnCY, FString::Printf(TEXT("%s:"), *EXOLOC("Режим доступа", "Access mode")), 12.5f * Sc, ExoUI::ColTextDim, true);
				(void)ModeLabelW;
				for (int32 i = 0; i < 3; ++i)
				{
					const FBPRect& B = L.ModeBtns[i];
					const bool bActive = (static_cast<int32>(S.AccessMode) == i);
					const bool bHover = L.bIsOwner && bMouseInside && B.Contains(LastMousePos);
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(B.X, B.Y), FVector2D(B.W, B.H), B.H * 0.5f,
						bActive ? (L.bIsOwner && bHover ? ExoUI::ColAccentHi : ExoUI::ColAccent) : (bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot),
						bActive ? ExoUI::ColAccentHi : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder), 1.2f * Sc);
					DrawTextC(Out, L0 + 4, Geo, B.Center().X, B.Center().Y, AccessModeLabel(i), 12.f * Sc,
						bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (L.bIsOwner ? ExoUI::ColText : ExoUI::ColTextDim), true, 0.5f);
				}
				// mode description
				DrawTextC(Out, L0 + 3, Geo, AR, BtnCY, AccessModeHint(static_cast<int32>(S.AccessMode)), 11.f * Sc, ExoUI::ColTextFaint, false, 1.0f);
			}

			// hint lines
			{
				TArray<FString> Lines;
				WrapText(EXOLOC("Доступ к блокам постройки и строительству/разрушению в радиусе 50 м. Владелец всегда имеет полный доступ; остальным игрокам права выдаются индивидуально.", "Access to the structure blocks and to building/destroying within a 50 m radius. The owner always has full access; other players are granted rights individually."),
					11.5f * Sc, false, AR - AX, 2, Lines);
				float TY = L.AccessHintY;
				for (const FString& Line : Lines)
				{
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(AX, TY), Line, 11.5f * Sc, ExoUI::ColTextDim, false);
					TY += 15.f * Sc;
				}
				if (!L.bIsOwner)
				{
					DrawTextC(Out, L0 + 3, Geo, AX, TY + 12.f * Sc, FString::Printf(TEXT("%s — %s"), *EXOLOC("Только просмотр", "Read-only"), *EXOLOC("управлять доступом может только владелец базы", "only the base owner can manage access")), 11.5f * Sc, ExoUI::ColStatOrange, true);
				}
				else
				{
					DrawTextC(Out, L0 + 3, Geo, AX, TY + 12.f * Sc, EXOLOC("Нажмите на чип, чтобы выдать или отозвать право; изменения применяются на сервере.", "Click a chip to grant or revoke a right; changes are applied by the server."), 11.f * Sc, ExoUI::ColTextFaint, false);
				}
			}

			// column captions
			{
				const float CY = L.AccessColCaptionsY;
				DrawTextC(Out, L0 + 3, Geo, AX + 46.f * Sc, CY, EXOLOC("ИГРОК", "PLAYER"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				if (L.AccessRows.Num() > 0)
				{
					const float ChipH = 32.f * Sc;
					const float ChipW = FMath::Min(156.f * Sc, L.PlayerListView.W * 0.19f);
					const float RevokeW = 108.f * Sc;
					const float RX = L.PlayerListView.R() - 12.f * Sc;
					DrawTextC(Out, L0 + 3, Geo, RX - ChipW * 0.5f, CY, EXOLOC("СТРОЙКА ±50 М", "BUILD ±50 M"), 9.5f * Sc, ExoUI::ColTextFaint, true, 0.5f);
					DrawTextC(Out, L0 + 3, Geo, RX - ChipW - 8.f * Sc - ChipW * 0.5f, CY, EXOLOC("ИСПОЛЬЗОВАНИЕ", "USE"), 9.5f * Sc, ExoUI::ColTextFaint, true, 0.5f);
					bool bAnySynthetic = false;
					for (const FAccessRow& Row : L.AccessRows)
					{
						bAnySynthetic = bAnySynthetic || Row.bSynthetic;
					}
					if (bAnySynthetic)
					{
						DrawTextC(Out, L0 + 3, Geo, RX - ChipW * 2.f - 16.f * Sc - RevokeW * 0.5f, CY, EXOLOC("ОТОЗВАТЬ", "REVOKE"), 9.5f * Sc, ExoUI::ColTextFaint, true, 0.5f);
					}
					(void)ChipH;
				}
			}

			// player rows
			{
				const FBPRect& V = L.PlayerListView;
				Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));
				if (L.AccessRows.Num() == 0)
				{
					DrawTextC(Out, L0 + 4, Geo, V.X + V.W * 0.5f, V.Y + 44.f * Sc, EXOLOC("Список игроков пуст", "The player list is empty"), 12.5f * Sc, ExoUI::ColTextDim, false, 0.5f);
				}
				const float ChipH = 32.f * Sc;
				const float ChipW = FMath::Min(156.f * Sc, V.W * 0.19f);
				const float RevokeW = 108.f * Sc;
				for (int32 r = 0; r < L.AccessRows.Num(); ++r)
				{
					const FAccessRow& Row = L.AccessRows[r];
					const float RY = V.Y + static_cast<float>(r) * L.PlayerRowStride - L.PlayerScroll;
					if (RY + L.PlayerRowH < V.Y - 1.f * Sc || RY > V.B() + 1.f * Sc)
					{
						continue;
					}
					const FBPRect RowR(V.X, RY, V.W, L.PlayerRowH);
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(RowR.X, RowR.Y), FVector2D(RowR.W, RowR.H), 10.f * Sc,
						Row.bOwner ? FLinearColor(0.165f, 0.118f, 0.075f, 0.92f) : FLinearColor(0.084f, 0.091f, 0.106f, 0.86f),
						Row.bOwner ? ExoUI::ColAccentLine : (Row.bSelf ? WithA(ExoUI::ColBorderHi, 1.2f) : ExoUI::ColBorder), 1.f * Sc);
					const float CY = RowR.Center().Y;
					// avatar
					const FVector2D AC(RowR.X + 26.f * Sc, CY);
					ExoUI::DrawCircle(Out, L0 + 4, Geo, AC, 16.f * Sc,
						Row.bOwner ? FLinearColor(0.26f, 0.16f, 0.08f, 0.95f) : (Row.bOnline ? FLinearColor(0.10f, 0.13f, 0.17f, 0.95f) : FLinearColor(0.11f, 0.115f, 0.13f, 0.9f)),
						Row.bOwner ? ExoUI::ColAccentLine : ExoUI::ColBorder, 1.f * Sc);
					ExoUI::DrawIcon(Out, L0 + 5, Geo, AC, 17.f * Sc, FName(TEXT("user")), Row.bOwner ? ExoUI::ColAccentHi : (Row.bOnline ? ExoUI::ColText : ExoUI::ColTextFaint), 1.7f * Sc);

					// name + badges
					float TX = RowR.X + 50.f * Sc;
					const float BadgesW = ChipW * 2.f + 8.f * Sc + 16.f * Sc + (Row.bSynthetic ? RevokeW + 8.f * Sc : 0.f);
					const float NameMaxW = FMath::Max(60.f * Sc, RowR.W - 50.f * Sc - BadgesW - 20.f * Sc);
					const FString NameTxt = (Row.bOwner && Row.bSelf) ? FString::Printf(TEXT("%s (%s)"), *Row.Name, *EXOLOC("Вы", "You")) : Row.Name;
					const float NameW = DrawTextC(Out, L0 + 5, Geo, TX, CY, ExoUI::Ellipsize(NameTxt, 13.5f * Sc, true, NameMaxW), 13.5f * Sc, Row.bOnline || Row.bOwner ? ExoUI::ColText : ExoUI::ColTextDim, true);
					TX += FMath::Min(NameW + 10.f * Sc, NameMaxW + 10.f * Sc);
					if (Row.bOwner)
					{
						TX += DrawPill(Out, L0 + 5, Geo, TX, CY, EXOLOC("Владелец", "Owner"), 9.f * Sc, WithA(ExoUI::ColAccent, 0.22f), ExoUI::ColAccentLine, ExoUI::ColAccentHi, 7.f * Sc) + 6.f * Sc;
					}
					if (Row.bSelf && !Row.bOwner)
					{
						TX += DrawPill(Out, L0 + 5, Geo, TX, CY, EXOLOC("Вы", "You"), 9.f * Sc, WithA(ExoUI::ColGreen, 0.20f), WithA(ExoUI::ColGreen, 0.55f), ExoUI::ColGreen, 7.f * Sc) + 6.f * Sc;
					}
					if (!Row.bOnline)
					{
						TX += DrawPill(Out, L0 + 5, Geo, TX, CY, EXOLOC("Не в сети", "Offline"), 9.f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.06f), ExoUI::ColBorder, ExoUI::ColTextFaint, 7.f * Sc) + 6.f * Sc;
					}

					// chips: use / build / revoke
					const bool bUse = Row.bOwner || Sum.AllowedUsePlayers.Contains(Row.PlayerId);
					const bool bBuild = Row.bOwner || Sum.AllowedBuildPlayers.Contains(Row.PlayerId);
					const bool bClickable = L.bIsOwner && !Row.bOwner;
					float RX = RowR.R() - 12.f * Sc;
					if (Row.bSynthetic)
					{
						const FBPRect RB(RX - RevokeW, CY - ChipH * 0.5f, RevokeW, ChipH);
						const bool bHover = bClickable && bMouseInside && V.Contains(LastMousePos) && RB.Contains(LastMousePos);
						ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(RB.X, RB.Y), FVector2D(RB.W, RB.H), 8.f * Sc, bHover ? FLinearColor(0.93f, 0.27f, 0.27f, 0.26f) : ExoUI::ColSlot, bHover ? ExoUI::ColRed : WithA(ExoUI::ColRed, 0.55f), 1.1f * Sc);
						DrawTextC(Out, L0 + 5, Geo, RB.Center().X, RB.Center().Y, EXOLOC("Отозвать", "Revoke"), 11.f * Sc, bHover ? FLinearColor(1.f, 0.8f, 0.78f, 1.f) : FLinearColor(0.96f, 0.60f, 0.56f, 1.f), true, 0.5f);
						RX -= RevokeW + 8.f * Sc;
					}
					for (int32 Ci = 0; Ci < 2; ++Ci)
					{
						const bool bIsBuildChip = (Ci == 0);
						const FBPRect CR(RX - ChipW, CY - ChipH * 0.5f, ChipW, ChipH);
						const bool bGranted = bIsBuildChip ? bBuild : bUse;
						const bool bHover = bClickable && bMouseInside && V.Contains(LastMousePos) && CR.Contains(LastMousePos);
						FLinearColor Fill;
						FLinearColor Border;
						FLinearColor TxtCol;
						if (bGranted)
						{
							Fill = (bClickable && bHover) ? ExoUI::ColAccentHi : (bClickable ? ExoUI::ColAccent : WithA(ExoUI::ColAccent, 0.82f));
							Border = ExoUI::ColAccentHi;
							TxtCol = FLinearColor(0.07f, 0.07f, 0.08f, 1.f);
						}
						else
						{
							Fill = (bClickable && bHover) ? ExoUI::ColSlotHi : ExoUI::ColSlot;
							Border = (bClickable && bHover) ? ExoUI::ColAccentLine : ExoUI::ColBorder;
							TxtCol = bClickable ? ExoUI::ColTextDim : ExoUI::ColTextFaint;
						}
						ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(CR.X, CR.Y), FVector2D(CR.W, CR.H), 8.f * Sc, Fill, Border, 1.2f * Sc);
						const FString ChipTxt = bIsBuildChip ? EXOLOC("Стройка ±50 м", "Build ±50 m") : EXOLOC("Использование", "Use");
						DrawTextC(Out, L0 + 5, Geo, CR.Center().X, CR.Center().Y, ChipTxt, 11.f * Sc, TxtCol, bGranted, 0.5f);
						RX -= ChipW + 8.f * Sc;
					}
				}
				Out.PopClip();
				if (L.PlayerMaxScroll > 0.5f)
				{
					const float TrackX = V.R() - 2.f * Sc;
					const float ContentH = V.H + L.PlayerMaxScroll;
					const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 24.f * Sc, V.H);
					const float ThumbY = V.Y + (V.H - ThumbH) * (L.PlayerScroll / FMath::Max(L.PlayerMaxScroll, 1.f));
					ExoUI::DrawRounded(Out, L0 + 6, Geo, FVector2D(TrackX, V.Y), FVector2D(2.5f * Sc, V.H), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.06f));
					ExoUI::DrawRounded(Out, L0 + 7, Geo, FVector2D(TrackX, ThumbY), FVector2D(2.5f * Sc, ThumbH), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.26f));
				}
			}
			(void)LocalPid;
		}

		// ------------------------------------------------------------------------------------------------------------
		// Stage 5.6: Tab 4 «Движение» — telemetry summary strip, vehicle unit list (left) and unit settings (right)
		// ------------------------------------------------------------------------------------------------------------
		void PaintMovement(FSlateWindowElementList& Out, int32 Base, const FGeometry& Geo, const FExoStructure& S) const
		{
			const FBPLayout& L = Layout;
			const float Sc = L.S;
			const int32 L0 = Base;
			const FBPRect& C = L.Content;
			const FExoVehicleState& Veh = S.Vehicle;
			const bool bPilot = IsPilotMode();

			auto FmtPower = [&](float W) -> FString
			{
				if (FMath::Abs(W) >= 1000.f)
				{
					return FString::Printf(TEXT("%s %s"), *FmtNum(W / 1000.f, 2), *EXOLOC("кВт", "kW"));
				}
				return FString::Printf(TEXT("%s %s"), *FmtNum(W, 0), *EXOLOC("Вт", "W"));
			};

			// ---- empty state: no complete wheel / track blocks ----
			if (!L.bMoveHasUnits)
			{
				DrawCard(Out, L0 + 1, Geo, Sc, C, FLinearColor(0.066f, 0.074f, 0.090f, 0.88f));
				const float CX = C.X + C.W * 0.5f;
				const float CY = C.Y + C.H * 0.42f;
				ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(CX - 34.f * Sc, CY - 44.f * Sc), FVector2D(68.f * Sc, 68.f * Sc), 16.f * Sc,
					FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), ExoUI::ColAccentLine, 1.2f * Sc);
				ExoUI::DrawIcon(Out, L0 + 3, Geo, FVector2D(CX, CY - 10.f * Sc), 38.f * Sc, FName(TEXT("vehicle")), ExoUI::ColAccent, 2.0f * Sc);
				DrawTextC(Out, L0 + 3, Geo, CX, CY + 52.f * Sc, EXOLOC("Установите колёса или гусеницы под корпусом постройки", "Attach wheels or tracks underneath the structure"), 15.f * Sc, ExoUI::ColText, true, 0.5f);
				DrawTextC(Out, L0 + 3, Geo, CX, CY + 76.f * Sc, EXOLOC("Блоки «Колесо» и «Гусеница» находятся в категории строительства «Движение».", "Wheel and Track blocks live in the build menu category «Movement»."), 11.5f * Sc, ExoUI::ColTextDim, false, 0.5f);
				return;
			}

			// ============================================================ summary strip
			{
				const FBPRect& R = L.MoveSum;
				DrawCard(Out, L0 + 1, Geo, Sc, R, FLinearColor(0.076f, 0.084f, 0.101f, 0.90f));
				const float PadX = 18.f * Sc;
				const float TopCap = R.Y + 10.f * Sc;

				// --- speed column
				const float SpeedW = 172.f * Sc;
				ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(R.X + PadX, TopCap), EXOLOC("СКОРОСТЬ", "SPEED"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				{
					const FString SpdTxt = FString::Printf(TEXT("%d"), FMath::RoundToInt(Veh.SpeedKmh));
					const bool bMoving = FMath::Abs(Veh.SpeedKmh) > 0.5f;
					const float SpdW = DrawTextC(Out, L0 + 2, Geo, R.X + PadX, R.Y + 47.f * Sc, SpdTxt, 30.f * Sc, bMoving ? ExoUI::ColText : ExoUI::ColTextFaint, true);
					DrawTextC(Out, L0 + 2, Geo, R.X + PadX + SpdW + 8.f * Sc, R.Y + 55.f * Sc, EXOLOC("км/ч", "km/h"), 12.f * Sc, ExoUI::ColTextDim, true);
					const bool bAct = Veh.bVehicleActive;
					ExoUI::DrawCircle(Out, L0 + 2, Geo, FVector2D(R.X + PadX + 5.f * Sc, R.Y + 74.f * Sc), 4.f * Sc, bAct ? ExoUI::ColGreen : ExoUI::ColTextFaint);
					DrawTextC(Out, L0 + 2, Geo, R.X + PadX + 15.f * Sc, R.Y + 74.f * Sc, bAct ? EXOLOC("Движители активны", "Vehicle active") : EXOLOC("Движители не активны", "Vehicle inactive"), 10.5f * Sc, bAct ? ExoUI::ColGreen : ExoUI::ColTextFaint, true);
				}
				float DX = R.X + PadX + SpeedW;
				ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(DX, R.Y + 14.f * Sc), FVector2D(1.f * Sc, R.H - 28.f * Sc), WithA(ExoUI::ColBorder, 0.9f));
				DX += 16.f * Sc;
				// --- input bars: throttle (signed), steer (signed), brake (0..1)
				const float BarW = FMath::Clamp((R.W - PadX * 2.f - SpeedW - 34.f * Sc - 330.f * Sc - 32.f * Sc) / 3.f, 52.f * Sc, 104.f * Sc);
				const float BarGap = 14.f * Sc;
				const float TrackH = 9.f * Sc;
				auto PaintInputBar = [&](float X, const FString& Cap, const FString& ValTxt, float Frac01, bool bBipolar, const FLinearColor& Fill)
				{
					ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(X, TopCap + 4.f * Sc), Cap, 10.f * Sc, ExoUI::ColTextDim, true);
					DrawTextC(Out, L0 + 2, Geo, X + BarW, TopCap + 10.f * Sc, ValTxt, 10.f * Sc, ExoUI::ColText, true, 1.0f);
					const FBPRect Bar(X, R.Y + 44.f * Sc, BarW, TrackH);
					ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(Bar.X, Bar.Y), FVector2D(Bar.W, Bar.H), TrackH * 0.5f, FLinearColor(0.03f, 0.035f, 0.045f, 0.9f), WithA(ExoUI::ColBorder, 0.9f), 1.f * Sc);
					const float Inner = Bar.W - 2.f * Sc;
					if (bBipolar)
					{
						const float Mid = Bar.X + Bar.W * 0.5f;
						ExoUI::DrawRect(Out, L0 + 3, Geo, FVector2D(Mid - 0.5f * Sc, Bar.Y - 2.f * Sc), FVector2D(1.f * Sc, Bar.H + 4.f * Sc), ExoUI::ColBorderHi);
						const float Fv = FMath::Clamp(Frac01, -1.f, 1.f);
						const float FW = FMath::Abs(Fv) * Inner * 0.5f;
						if (FW > 0.5f)
						{
							const float FX = Fv >= 0.f ? Mid : Mid - FW;
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(FX, Bar.Y + 1.f * Sc), FVector2D(FMath::Max(FW, TrackH), Bar.H - 2.f * Sc), TrackH * 0.4f, Fill);
						}
					}
					else
					{
						const float FW = FMath::Clamp(Frac01, 0.f, 1.f) * Inner;
						if (FW > 0.5f)
						{
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Bar.X + 1.f * Sc, Bar.Y + 1.f * Sc), FVector2D(FMath::Max(FW, TrackH), Bar.H - 2.f * Sc), TrackH * 0.4f, Fill);
						}
					}
				};
				PaintInputBar(DX, EXOLOC("ГАЗ", "THROTTLE"), FString::Printf(TEXT("%+d%%"), FMath::RoundToInt(FMath::Clamp(Veh.Throttle, -1.f, 1.f) * 100.f)), Veh.Throttle, true, ExoUI::ColAccent);
				DX += BarW + BarGap;
				PaintInputBar(DX, EXOLOC("РУЛЬ", "STEER"), FString::Printf(TEXT("%+d%%"), FMath::RoundToInt(FMath::Clamp(Veh.Steer, -1.f, 1.f) * 100.f)), Veh.Steer, true, ExoUI::ColCyan);
				DX += BarW + BarGap;
				PaintInputBar(DX, EXOLOC("ТОРМОЗ", "BRAKE"), FString::Printf(TEXT("%d%%"), FMath::RoundToInt(FMath::Clamp(Veh.Brake, 0.f, 1.f) * 100.f)), Veh.Brake, false, ExoUI::ColRed);
				DX += BarW + 18.f * Sc;
				ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(DX, R.Y + 14.f * Sc), FVector2D(1.f * Sc, R.H - 28.f * Sc), WithA(ExoUI::ColBorder, 0.9f));
				DX += 16.f * Sc;

				// --- power column
				ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(DX, TopCap), EXOLOC("ЭНЕРГИЯ", "POWER"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				{
					const FString StatTxt = FString::Printf(TEXT("%s: %d"), *EXOLOC("Движителей", "Units"), L.MoveUnits.Num());
					DrawTextC(Out, L0 + 2, Geo, R.R() - PadX, TopCap + 6.f * Sc, StatTxt, 10.5f * Sc, ExoUI::ColTextDim, true, 1.0f);
				}
				{
					const float AvailW = FMath::Max(120.f * Sc, (R.R() - PadX) - DX);
					const float CellW = AvailW / 4.f;
					struct FStat { const TCHAR* Ru; const TCHAR* En; FString Val; FLinearColor Col; };
					const FStat Stats[4] = {
						{ TEXT("Сейчас"), TEXT("Now"), FmtPower(Veh.PowerW), ExoUI::ColAccentHi },
						{ TEXT("Средняя"), TEXT("Average"), FmtPower(Veh.AvgPowerW), ExoUI::ColText },
						{ TEXT("Пик"), TEXT("Peak"), FmtPower(Veh.PeakPowerW), ExoUI::ColStatOrange },
						{ TEXT("Макс. оценка"), TEXT("Est. max"), FmtPower(Veh.EstMaxPowerW), ExoUI::ColCyan },
					};
					for (int32 i = 0; i < 4; ++i)
					{
						const float X = DX + static_cast<float>(i) * CellW;
						if (i > 0)
						{
							ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(X - 6.f * Sc, R.Y + 40.f * Sc), FVector2D(1.f * Sc, 34.f * Sc), WithA(ExoUI::ColBorder, 0.7f));
						}
						ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(X, R.Y + 36.f * Sc), ExoLoc::Tr(Stats[i].Ru, Stats[i].En), 9.5f * Sc, ExoUI::ColTextFaint, true);
						DrawTextC(Out, L0 + 2, Geo, X, R.Y + 60.f * Sc, Stats[i].Val, 15.f * Sc, Stats[i].Col, true);
					}
				}
			}

			// ============================================================ left column: unit list
			{
				const FBPRect& Card = L.MoveListCard;
				DrawCard(Out, L0 + 1, Geo, Sc, Card, FLinearColor(0.064f, 0.071f, 0.086f, 0.88f));
				ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(Card.X + 14.f * Sc, Card.Y + 11.f * Sc), EXOLOC("ДВИЖИТЕЛИ", "VEHICLE UNITS"), 10.f * Sc, ExoUI::ColTextFaint, true);
				DrawTextC(Out, L0 + 2, Geo, Card.R() - 14.f * Sc, Card.Y + 18.f * Sc, FString::Printf(TEXT("%d"), L.MoveUnits.Num()), 10.5f * Sc, ExoUI::ColTextDim, true, 1.0f);
				ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(Card.X + 12.f * Sc, Card.Y + 31.f * Sc), FVector2D(Card.W - 24.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));

				const FBPRect& V = L.MoveListView;
				Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));
				for (const FMoveUnitRowVis& Row : L.MoveRows)
				{
					if (!S.Blocks.IsValidIndex(Row.Block))
					{
						continue;
					}
					const FExoBlockInstance& B = S.Blocks[Row.Block];
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (!Def)
					{
						continue;
					}
					const FBPRect& RR = Row.Rect;
					const bool bSel = (Row.Block == L.MoveSelBlock);
					const bool bHover = bMouseInside && RR.Contains(LastMousePos) && V.Contains(LastMousePos);
					const FLinearColor Fill = bSel ? FLinearColor(0.175f, 0.118f, 0.072f, 0.95f)
						: (bHover ? FLinearColor(0.115f, 0.125f, 0.145f, 0.92f) : FLinearColor(0.080f, 0.087f, 0.102f, 0.82f));
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(RR.X, RR.Y), FVector2D(RR.W, RR.H), 10.f * Sc, Fill,
						bSel ? ExoUI::ColAccent : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder), bSel ? 1.6f * Sc : 1.f * Sc);
					if (bSel)
					{
						ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(RR.X + 0.5f * Sc, RR.Y + 9.f * Sc), FVector2D(3.f * Sc, RR.H - 18.f * Sc), 1.5f * Sc, ExoUI::ColAccent);
					}
					ExoUI::DrawItemIcon(Out, L0 + 5, Geo, FVector2D(RR.X + 25.f * Sc, RR.Y + 24.f * Sc), 31.f * Sc, Def->IconId, Def->Tint, 1.f);
					const float TextX = RR.X + 46.f * Sc;
					const float RightX = RR.R() - 10.f * Sc;
					// line 1: name + #index
					const FString IdxTxt = FString::Printf(TEXT("#%d"), Row.UnitIdx + 1);
					const float IdxW = static_cast<float>(ExoUI::MeasureText(IdxTxt, 10.5f * Sc, true).X);
					DrawTextC(Out, L0 + 5, Geo, RightX, RR.Y + 15.f * Sc, IdxTxt, 10.5f * Sc, bSel ? ExoUI::ColAccentHi : ExoUI::ColTextFaint, true, 1.0f);
					const float NameMaxW = FMath::Max(20.f * Sc, RightX - IdxW - 6.f * Sc - TextX);
					ExoUI::DrawText(Out, L0 + 5, Geo, FVector2D(TextX, RR.Y + 7.f * Sc), ExoUI::Ellipsize(ExoBlocks::DisplayName(Def->Id), 12.f * Sc, bSel, NameMaxW), 12.f * Sc,
						bSel ? ExoUI::ColText : FLinearColor(0.92f, 0.93f, 0.95f, 1.f), bSel);
					// line 2: contact / airborne · load kg · current power W
					const FExoVehicleBlockState& VS = B.VehicleState;
					const bool bContact = VS.bContact != 0;
					float LX = TextX;
					ExoUI::DrawCircle(Out, L0 + 5, Geo, FVector2D(LX + 3.f * Sc, RR.Y + 29.f * Sc), 3.f * Sc, bContact ? ExoUI::ColGreen : ExoUI::ColTextFaint);
					LX += 10.f * Sc;
					const FString ContactTxt = bContact ? EXOLOC("Контакт", "Contact") : EXOLOC("В воздухе", "Airborne");
					LX += DrawTextC(Out, L0 + 5, Geo, LX, RR.Y + 29.f * Sc, ContactTxt, 10.f * Sc, bContact ? ExoUI::ColGreen : ExoUI::ColTextFaint, false);
					LX += 6.f * Sc;
					LX += DrawTextC(Out, L0 + 5, Geo, LX, RR.Y + 29.f * Sc, FString::Printf(TEXT("· %s %s"), *FmtNum(VS.LoadN / 9.81f, 0), *EXOLOC("кг", "kg")), 10.f * Sc, ExoUI::ColTextDim, false) + 6.f * Sc;
					DrawTextC(Out, L0 + 5, Geo, LX, RR.Y + 29.f * Sc, FString::Printf(TEXT("· %s"), *FmtPower(VS.PowerW)), 10.f * Sc, VS.PowerW > 0.5f ? ExoUI::ColAccentHi : ExoUI::ColTextDim, false);
					// line 3: average + estimated max power of this block
					const float* AvgP = Veh.AvgPowerByBlock.Find(Row.Block);
					const float* EstP = Veh.EstMaxPowerByBlock.Find(Row.Block);
					const FString StatLine = FString::Printf(TEXT("%s: %s %s · %s: %s %s"),
						*EXOLOC("Средняя", "Avg"), *FmtNum(AvgP ? *AvgP : 0.f, 0), *EXOLOC("Вт", "W"),
						*EXOLOC("Макс. оценка", "Est. max"), *FmtNum(EstP ? *EstP : 0.f, 0), *EXOLOC("Вт", "W"));
					DrawTextC(Out, L0 + 5, Geo, TextX, RR.Y + 45.f * Sc, ExoUI::Ellipsize(StatLine, 9.5f * Sc, false, FMath::Max(20.f * Sc, RightX - TextX)), 9.5f * Sc, ExoUI::ColTextFaint, false);
				}
				Out.PopClip();
				if (L.MoveMaxScroll > 0.5f)
				{
					const float TrackX = V.R() - 1.f * Sc;
					const float ContentH = V.H + L.MoveMaxScroll;
					const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 24.f * Sc, V.H);
					const float ThumbY = V.Y + (V.H - ThumbH) * (L.MoveScroll / FMath::Max(L.MoveMaxScroll, 1.f));
					ExoUI::DrawRounded(Out, L0 + 6, Geo, FVector2D(TrackX, V.Y), FVector2D(2.5f * Sc, V.H), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.06f));
					ExoUI::DrawRounded(Out, L0 + 7, Geo, FVector2D(TrackX, ThumbY), FVector2D(2.5f * Sc, ThumbH), 1.2f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.26f));
				}
			}

			// ============================================================ right column: selected unit settings
			if (S.Blocks.IsValidIndex(L.MoveSelBlock))
			{
				const FExoBlockInstance& SelB = S.Blocks[L.MoveSelBlock];
				const FExoBlockDef* Def = ExoBlocks::Find(SelB.DefId);
				const FBPRect& Card = L.MoveSetCard;
				DrawCard(Out, L0 + 1, Geo, Sc, Card, FLinearColor(0.066f, 0.074f, 0.090f, 0.90f));
				const int32 UnitIdx = L.MoveUnits.Find(L.MoveSelBlock);
				if (Def)
				{
					// header: icon badge + name + footprint subtitle + block index pill
					ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(Card.X + 16.f * Sc, Card.Y + 12.f * Sc), FVector2D(38.f * Sc, 38.f * Sc), 10.f * Sc,
						FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), ExoUI::ColAccentLine, 1.f * Sc);
					ExoUI::DrawItemIcon(Out, L0 + 3, Geo, FVector2D(Card.X + 35.f * Sc, Card.Y + 31.f * Sc), 29.f * Sc, Def->IconId, Def->Tint, 1.f);
					const FString PartName = ExoBlocks::DisplayName(Def->Id);
					DrawTextC(Out, L0 + 3, Geo, Card.X + 64.f * Sc, Card.Y + 22.f * Sc, FString::Printf(TEXT("%s  #%d"), *PartName, UnitIdx + 1), 14.5f * Sc, ExoUI::ColText, true);
					FString SubTxt;
					if (Def->VehiclePart == EExoVehiclePart::Wheel)
					{
						SubTxt = FString::Printf(TEXT("%s · %s %d %s"), *EXOLOC("Колесо", "Wheel"), *EXOLOC("диаметр", "diameter"), FMath::Max(1, Def->VehicleSizeBlocks), *EXOLOC("бл.", "blk"));
					}
					else
					{
						SubTxt = FString::Printf(TEXT("%s · %d×%d %s"), *EXOLOC("Гусеница", "Track"), FMath::Max(1, Def->VehicleWidthBlocks), FMath::Max(1, Def->VehicleSizeBlocks), *EXOLOC("бл.", "blk"));
					}
					DrawTextC(Out, L0 + 3, Geo, Card.X + 64.f * Sc, Card.Y + 42.f * Sc, SubTxt, 10.5f * Sc, ExoUI::ColTextDim, false);
					const FString PillTxt = FString::Printf(TEXT("%s #%d"), *EXOLOC("Блок", "Block"), L.MoveSelBlock);
					const float PillW = static_cast<float>(ExoUI::MeasureText(PillTxt, 10.5f * Sc, true).X) + 20.f * Sc;
					DrawPill(Out, L0 + 2, Geo, Card.R() - 16.f * Sc - PillW, Card.Y + 22.f * Sc, PillTxt, 10.5f * Sc, FLinearColor(0.075f, 0.085f, 0.102f, 0.92f), ExoUI::ColBorder, ExoUI::ColTextDim, 10.f * Sc);
					const float* AvgP = Veh.AvgPowerByBlock.Find(L.MoveSelBlock);
					const float* PeakP = Veh.PeakPowerByBlock.Find(L.MoveSelBlock);
					const float* EstP = Veh.EstMaxPowerByBlock.Find(L.MoveSelBlock);
					const FString PowLine = FString::Printf(TEXT("%s %s · %s %s · %s %s · %s %s"),
						*FmtPower(SelB.VehicleState.PowerW), *EXOLOC("сейчас", "now"),
						*FmtPower(AvgP ? *AvgP : 0.f), *EXOLOC("средн.", "avg"),
						*FmtPower(PeakP ? *PeakP : 0.f), *EXOLOC("пик", "peak"),
						*FmtPower(EstP ? *EstP : 0.f), *EXOLOC("оценка", "est."));
					DrawTextC(Out, L0 + 3, Geo, Card.R() - 16.f * Sc, Card.Y + 42.f * Sc, PowLine, 10.f * Sc, ExoUI::ColTextFaint, false, 1.0f);
					ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(Card.X + 14.f * Sc, Card.Y + 56.f * Sc), FVector2D(Card.W - 28.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
				}

				// ---- clipped settings rows ----
				const FBPRect& V = L.MoveSetView;
				Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));
				const bool bCanDragHere = bMoveDragActive && MoveDragBlock == L.MoveSelBlock;

				// sliders
				for (const FMoveSliderVis& Sl : L.MoveSliders)
				{
					const FBPRect& Row = Sl.Row;
					if (Row.B() < V.Y - 2.f * Sc || Row.Y > V.B() + 2.f * Sc)
					{
						continue;
					}
					const bool bDraggingThis = bCanDragHere && MoveDragField == Sl.Field;
					float Val = SelB.Vehicle.Get(Sl.Field);
					if (bDraggingThis)
					{
						Val = MoveDragValue; // smooth local preview while dragging (remote clients receive StructureSync late)
					}
					const float Frac = FMath::Clamp((Val - Sl.Min) / FMath::Max(0.0001f, Sl.Max - Sl.Min), 0.f, 1.f);
					const float RowHover = bMouseInside && Row.Contains(LastMousePos) && V.Contains(LastMousePos);
					const float LabelY = Row.Y + 13.f * Sc;
					DrawTextC(Out, L0 + 3, Geo, Row.X, LabelY, VehFieldLabelDisp(Sl.Field), 12.f * Sc, bDraggingThis ? ExoUI::ColAccentHi : ExoUI::ColText, bDraggingThis);
					FExoVehicleSettings Preview = SelB.Vehicle;
					if (bDraggingThis)
					{
						Preview.Set(Sl.Field, Val);
					}
					DrawTextC(Out, L0 + 4, Geo, Row.R(), LabelY, VehFormatValueDisp(Sl.Field, Preview), 12.f * Sc, bDraggingThis ? ExoUI::ColAccentHi : ExoUI::ColText, true, 1.0f);

					// stepper buttons
					auto PaintStep = [&](const FBPRect& BR, bool bPlus)
					{
						const bool bHover = bMouseInside && BR.Contains(LastMousePos) && V.Contains(LastMousePos);
						ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(BR.X, BR.Y), FVector2D(BR.W, BR.H), 6.f * Sc,
							bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * Sc);
						ExoUI::DrawIcon(Out, L0 + 4, Geo, BR.Center(), 10.f * Sc, FName(bPlus ? TEXT("plus") : TEXT("minus")), bHover ? ExoUI::ColText : ExoUI::ColTextDim, 1.9f * Sc);
					};
					PaintStep(Sl.Minus, false);
					PaintStep(Sl.Plus, true);

					// track bar
					const FBPRect& Tr = Sl.Track;
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Tr.X, Tr.Y), FVector2D(Tr.W, Tr.H), Tr.H * 0.5f,
						FLinearColor(0.03f, 0.035f, 0.045f, 0.92f), RowHover || bDraggingThis ? WithA(ExoUI::ColAccent, 0.75f) : WithA(ExoUI::ColBorderHi, 0.9f), 1.f * Sc);
					const float InnerW = Tr.W - 2.f * Sc;
					const float FW = Frac * InnerW;
					if (FW > 0.5f)
					{
						ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(Tr.X + 1.f * Sc, Tr.Y + 1.f * Sc), FVector2D(FMath::Max(FW, Tr.H - 2.f * Sc), Tr.H - 2.f * Sc), FMath::Max(1.f, Tr.H * 0.5f - 1.f * Sc),
							bDraggingThis ? ExoUI::ColAccentHi : ExoUI::ColAccent);
					}
					const float HX = Tr.X + 1.f * Sc + FW;
					const float HY = Tr.Y + Tr.H * 0.5f;
					if (bDraggingThis || RowHover)
					{
						ExoUI::DrawCircle(Out, L0 + 4, Geo, FVector2D(HX, HY), 10.f * Sc, WithA(ExoUI::ColAccent, 0.28f));
					}
					ExoUI::DrawCircle(Out, L0 + 5, Geo, FVector2D(HX, HY), 7.f * Sc, bDraggingThis ? FLinearColor(1.f, 0.86f, 0.72f, 1.f) : FLinearColor(0.96f, 0.96f, 0.97f, 1.f), ExoUI::ColAccent, 2.f * Sc);
				}

				// discrete chips
				for (const FMoveChipVis& Chip : L.MoveChips)
				{
					const float ChipCY = Chip.Rect.Y + Chip.Rect.H * 0.5f;
					if (ChipCY < V.Y - 4.f * Sc || ChipCY > V.B() + 4.f * Sc)
					{
						continue;
					}
					if (Chip.Value == 0)
					{
						DrawTextC(Out, L0 + 3, Geo, Chip.Rect.X - 10.f * Sc, ChipCY, VehFieldLabelDisp(Chip.Field) + TEXT(":"), 12.f * Sc, ExoUI::ColText, false, 1.0f);
					}
					const int32 CurVal = FMath::RoundToInt(SelB.Vehicle.Get(Chip.Field));
					const bool bActive = (CurVal == Chip.Value);
					const bool bHover = bMouseInside && Chip.Rect.Contains(LastMousePos) && V.Contains(LastMousePos);
					const FLinearColor Fill = bActive ? ExoUI::ColAccent : (bHover ? ExoUI::ColSlotHi : ExoUI::ColSlot);
					const FLinearColor Border = bActive ? ExoUI::ColAccentHi : (bHover ? ExoUI::ColBorderHi : ExoUI::ColBorder);
					const FLinearColor TxtCol = bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (bHover ? ExoUI::ColText : ExoUI::ColTextDim);
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Chip.Rect.X, Chip.Rect.Y), FVector2D(Chip.Rect.W, Chip.Rect.H), Chip.Rect.H * 0.5f, Fill, Border, bActive ? 1.3f * Sc : 1.f * Sc);
					DrawTextC(Out, L0 + 4, Geo, Chip.Rect.Center().X, ChipCY, VehChipLabelDisp(Chip.Field, Chip.Value), 11.5f * Sc, TxtCol, true, 0.5f);
				}
				Out.PopClip();

				// ---- bottom note (pilot driving hints + power note) ----
				{
					const float NoteY = L.MoveNoteTop;
					ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(Card.X + 14.f * Sc, NoteY), FVector2D(Card.W - 28.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
					if (bPilot)
					{
						float HX = Card.X + 18.f * Sc;
						const float HY = L.MovePilotHintY + 9.f * Sc;
						auto DrawKeyBox = [&](const FString& Key)
						{
							const float KW = FMath::Max(24.f * Sc, static_cast<float>(ExoUI::MeasureText(Key, 10.f * Sc, true).X) + 12.f * Sc);
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(HX, HY - 9.f * Sc), FVector2D(KW, 18.f * Sc), 4.5f * Sc, ExoUI::ColSlotHi, ExoUI::ColAccentLine, 1.f * Sc);
							DrawTextC(Out, L0 + 4, Geo, HX + KW * 0.5f, HY, Key, 10.f * Sc, ExoUI::ColText, true, 0.5f);
							HX += KW + 5.f * Sc;
						};
						DrawKeyBox(TEXT("W/S"));
						HX += DrawTextC(Out, L0 + 4, Geo, HX, HY, EXOLOC("газ", "throttle"), 10.5f * Sc, ExoUI::ColTextDim, false) + 12.f * Sc;
						DrawKeyBox(TEXT("A/D"));
						HX += DrawTextC(Out, L0 + 4, Geo, HX, HY, EXOLOC("руль", "steer"), 10.5f * Sc, ExoUI::ColTextDim, false) + 12.f * Sc;
						DrawKeyBox(EXOLOC("Пробел", "Space"));
						HX += 4.f * Sc;
						const float RemW = FMath::Max(20.f * Sc, Card.R() - 16.f * Sc - HX);
						DrawTextC(Out, L0 + 4, Geo, HX, HY, ExoUI::Ellipsize(EXOLOC("тормоз", "brake"), 10.5f * Sc, false, RemW), 10.5f * Sc, ExoUI::ColTextDim, false);
					}
					const float NoteTextY = bPilot ? L.MovePilotHintY + 32.f * Sc : NoteY + 12.f * Sc;
					const FString NoteTxt = EXOLOC("Питание: колёса и гусеницы потребляют энергию от батарей/генераторов постройки; без энергии тяга пропадает.",
						"Power: wheels and tracks draw energy from the structure's batteries/generators; without power there is no traction.");
					const float NoteMaxW = FMath::Max(40.f * Sc, Card.W - 36.f * Sc);
					const FString NoteDisp = ExoUI::MeasureText(NoteTxt, 9.5f * Sc, false).X <= NoteMaxW ? NoteTxt : ExoUI::Ellipsize(NoteTxt, 9.5f * Sc, false, NoteMaxW);
					ExoUI::DrawText(Out, L0 + 3, Geo, FVector2D(Card.X + 18.f * Sc, NoteTextY), NoteDisp, 9.5f * Sc, ExoUI::ColTextFaint, false, 0.0f, false);
				}
			}
		}

		// ------------------------------------------------------------------------------------------------------------
		// Item tooltip (name / count / category / weight / description)
		// ------------------------------------------------------------------------------------------------------------
		void PaintTooltip(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo) const
		{
			const FBPLayout& L = Layout;
			if (!L.Panel.Contains(LastMousePos) || L.Tab != 2)
			{
				return;
			}
			const int32 SlotIdx = HitSlot(LastMousePos);
			if (SlotIdx == INDEX_NONE)
			{
				return;
			}
			const PBPSlotVis& V = L.Slots[SlotIdx];
			const FExoItemStack St = GetSlotStack(V);
			if (St.IsEmpty() || V.Slot < 0)
			{
				return;
			}
			const FExoItemDef* Def = ExoItems::Find(St.ItemId);
			const float S = L.S;
			const FString Name = ExoItems::DisplayName(St.ItemId);
			const FString CountTxt = FString::Printf(TEXT("×%d"), St.Count);
			const FString CatTxt = Def ? ExoItems::CategoryLabel(Def->Category) : FString();
			const float UnitMass = Def ? Def->MassKg : 0.f;
			const FString MassTxt = FString::Printf(TEXT("%s: %s (%s × %d)"), *EXOLOC("Масса", "Weight"), *FmtKg(UnitMass * static_cast<float>(St.Count)), *FmtKg(UnitMass), St.Count);
			const FString Desc = Def ? Def->Description : FString();

			const float MaxW = 264.f * S;
			const float NameFont = 12.5f * S;
			const float SmallFont = 10.5f * S;
			const float CountW = static_cast<float>(ExoUI::MeasureText(CountTxt, 11.5f * S, true).X);
			const float NameW = static_cast<float>(ExoUI::MeasureText(Name, NameFont, true).X);
			const float MetaW = FMath::Max(static_cast<float>(ExoUI::MeasureText(CatTxt, SmallFont, true).X), static_cast<float>(ExoUI::MeasureText(MassTxt, SmallFont, false).X));
			const float InnerW = FMath::Clamp(FMath::Max(NameW + CountW + 10.f * S, MetaW), 150.f * S, MaxW);
			TArray<FString> DescLines;
			if (!Desc.IsEmpty())
			{
				WrapText(Desc, SmallFont, false, InnerW, 4, DescLines);
			}
			const float Pad = 11.f * S;
			float H = Pad + 18.f * S + 15.f * S + 15.f * S + Pad;
			if (DescLines.Num() > 0)
			{
				H += 4.f * S + static_cast<float>(DescLines.Num()) * 14.f * S;
			}
			const float W = InnerW + Pad * 2.f;
			float TX = static_cast<float>(LastMousePos.X) + 18.f * S;
			float TY = static_cast<float>(LastMousePos.Y) + 18.f * S;
			if (TX + W > static_cast<float>(L.Size.X) - 8.f * S)
			{
				TX = static_cast<float>(LastMousePos.X) - W - 10.f * S;
			}
			if (TY + H > static_cast<float>(L.Size.Y) - 8.f * S)
			{
				TY = static_cast<float>(LastMousePos.Y) - H - 10.f * S;
			}
			TX = FMath::Max(6.f * S, TX);
			TY = FMath::Max(6.f * S, TY);

			ExoUI::DrawShadow(Out, Layer, Geo, FVector2D(TX, TY), FVector2D(W, H), 9.f * S, 10.f * S, 0.42f);
			ExoUI::DrawRounded(Out, Layer + 1, Geo, FVector2D(TX, TY), FVector2D(W, H), 9.f * S, FLinearColor(0.050f, 0.057f, 0.070f, 0.98f), ExoUI::ColBorderHi, 1.f * S);
			DrawTextC(Out, Layer + 2, Geo, TX + Pad, TY + Pad + 8.f * S, Name, NameFont, ExoUI::ColText, true);
			DrawTextC(Out, Layer + 2, Geo, TX + W - Pad, TY + Pad + 8.f * S, CountTxt, 11.5f * S, ExoUI::ColAccentHi, true, 1.0f);
			float LY = TY + Pad + 18.f * S + 3.f * S;
			if (!CatTxt.IsEmpty())
			{
				DrawTextC(Out, Layer + 2, Geo, TX + Pad, LY + 6.f * S, CatTxt, SmallFont, ExoUI::ColStatOrange, true);
			}
			LY += 15.f * S;
			DrawTextC(Out, Layer + 2, Geo, TX + Pad, LY + 6.f * S, MassTxt, SmallFont, ExoUI::ColTextDim, false);
			LY += 15.f * S;
			for (int32 i = 0; i < DescLines.Num(); ++i)
			{
				if (i == 0)
				{
					LY += 4.f * S;
				}
				ExoUI::DrawText(Out, Layer + 2, Geo, FVector2D(TX + Pad, LY), DescLines[i], SmallFont, ExoUI::ColTextDim, false);
				LY += 14.f * S;
			}
		}

	private:
		// ---- bound UI ----
		TWeakObjectPtr<UExoUISubsystem> UI;

		// ---- mouse / drag state ----
		mutable FVector2D LastMousePos = FVector2D::ZeroVector;
		mutable bool bMouseInside = false;
		mutable int32 SelectedSlotIdx = INDEX_NONE;
		int32 DragKind = 0;
		int32 DragBlock = INDEX_NONE;
		int32 DragInv = 0;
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
		mutable float MachineScroll = 0.f;
		mutable float CraftScroll = 0.f;
		mutable float PlayerScroll = 0.f;

		// ---- Stage 5.6 Movement tab state ----
		mutable int32 MoveSelBlock = INDEX_NONE; // selected vehicle unit (block index); validated in ComputeLayout
		mutable float MoveScroll = 0.f;
		bool bMoveDragActive = false;
		int32 MoveDragBlock = INDEX_NONE;
		EExoVehicleField MoveDragField = EExoVehicleField::Stiffness;
		float MoveDragTrackX = 0.f, MoveDragTrackW = 1.f, MoveDragMin = 0.f, MoveDragMax = 1.f, MoveDragValue = 0.f;
		// last request sent (duplicate suppression) + trailing value skipped by the 10 Hz drag throttle
		int32 MoveLastSentBlock = INDEX_NONE;
		EExoVehicleField MoveLastSentField = EExoVehicleField::Stiffness;
		float MoveLastSentValue = 0.f;
		double MoveLastSendTime = -100.0;
		bool bMovePending = false;
		int32 MovePendingBlock = INDEX_NONE;
		EExoVehicleField MovePendingField = EExoVehicleField::Stiffness;
		float MovePendingValue = 0.f;

		// ---- open / access-tab bookkeeping ----
		bool bWasOpen = false;
		int32 LastAccessTab = -1;
		double LastAccessRefresh = -100.0;

		// ---- cached layout / filtered views ----
		mutable FBPLayout Layout;
	};

} // namespace ExoBasePanelPrivate

using namespace ExoBasePanelPrivate;

namespace ExoUI
{
	TSharedRef<SWidget> CreateBasePanelWidget(UExoUISubsystem* UISubsystem)
	{
		return SNew(SExoBasePanel, UISubsystem);
	}
}
