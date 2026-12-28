// ExoWorld Stage 5 — construction & functional block registry (data only; no UI code).
// Agent BLOCKS. Definitions follow STAGE_5_ARCHITECTURE.md §4:
//   - 16 construction blocks: wood & stone x {block, wall, floor, ceiling, corner, stairs, slope, frame}
//   - 7 functional devices: conveyor (pipe), container, battery_large, battery_small, solar_panel, refiner, assembler
// Complete meshes live under /Game/Construction/Meshes (imported by Scripts/construction/import_construction_assets.py);
// every complete mesh carries its own PBR material instances, partial (grey) and frame (ghost) stages use the two masters.
#include "Construction/ExoBlockRegistry.h"
#include "Stage4/ExoItemRegistry.h"
#include "UI/ExoLocalization.h"

#include "HAL/CriticalSection.h"

namespace
{
	FCriticalSection GBlockRegistryLock;
	bool GBlockRegistryInitialized = false;

	TArray<FExoBlockDef> GBlocks;
	TMap<FName, int32> GBlockIndexById;

	const TCHAR* const GMeshDir = TEXT("/Game/Construction/Meshes");
	const TCHAR* const GMatDir = TEXT("/Game/Construction/Materials");
	const TCHAR* const GMatGreyClay = TEXT("/Game/Construction/Materials/M_Con_GreyClay.M_Con_GreyClay");
	const TCHAR* const GMatFrameGhost = TEXT("/Game/Construction/Materials/M_Con_FrameGhost.M_Con_FrameGhost");

	FString MeshAssetPath(const TCHAR* MeshName)
	{
		return FString::Printf(TEXT("%s/%s.%s"), GMeshDir, MeshName, MeshName);
	}

	FExoBlockDef MakeBase(const TCHAR* Id, const TCHAR* RuName, const TCHAR* EnName, const TCHAR* RuDesc, const TCHAR* EnDesc,
		EExoBlockCategory Category, EExoBlockFamily Family, const TCHAR* MeshName, const TCHAR* IconId, const FLinearColor& Tint)
	{
		FExoBlockDef Def;
		Def.Id = FName(Id);
		Def.NameRu = FString(RuName);
		Def.NameEn = FString(EnName);
		Def.DescRu = FString(RuDesc);
		Def.DescEn = FString(EnDesc);
		Def.Category = Category;
		Def.Family = Family;
		Def.MeshCompletePath = MeshAssetPath(MeshName);
		Def.PartialMaterialPath = GMatGreyClay;
		Def.FrameMaterialPath = GMatFrameGhost;
		Def.IconId = FName(IconId);
		Def.Tint = Tint;
		// capability defaults (data only)
		Def.bFunctional = false;
		Def.bConductive = true;       // completed blocks always conduct power
		Def.bStoresItems = false;
		Def.bIsPipe = false;
		Def.bGeneratesPower = false;
		Def.bConsumesPower = false;
		Def.bStoresPower = false;
		Def.PowerPeakW = 0.0f;
		Def.PowerUseW = 0.0f;
		Def.PowerCapWh = 0.0f;
		Def.MaxChargeW = 0.0f;
		Def.MaxDischargeW = 0.0f;
		Def.InputSlots = 0;
		Def.OutputSlots = 0;
		Def.DefaultFilter = EExoItemFilter::All;
		return Def;
	}

	void SetCost(TArray<FExoCraftIngredient>& Out, std::initializer_list<TPair<const TCHAR*, int32>> List)
	{
		Out.Reset();
		for (const TPair<const TCHAR*, int32>& Entry : List)
		{
			if (Entry.Value <= 0)
			{
				continue; // zero-count ingredients in the table mean "not part of this cost"
			}
			FExoCraftIngredient Ing;
			Ing.ItemId = FName(Entry.Key);
			Ing.Count = Entry.Value;
			Out.Add(Ing);
		}
	}

	void AddPort(FExoBlockDef& Def, const FIntVector& CellOffset, const FIntVector& Dir, bool bInput, bool bOutput, EExoItemFilter Filter = EExoItemFilter::All)
	{
		FExoPortDef Port;
		Port.CellOffset = CellOffset;
		Port.Dir = Dir;
		Port.bInput = bInput;
		Port.bOutput = bOutput;
		Port.Filter = Filter;
		Def.Ports.Add(Port);
	}

	void AddDef(FExoBlockDef&& Def)
	{
		GBlockIndexById.Add(Def.Id, GBlocks.Num());
		GBlocks.Add(MoveTemp(Def));
	}

	// ------------------------------------------------------------------------------------------------ registry build
	void BuildBlockRegistry()
	{
		const FLinearColor WoodTint(0.58f, 0.42f, 0.25f);
		const FLinearColor StoneTint(0.50f, 0.50f, 0.52f);
		const FLinearColor PipeTint(0.62f, 0.66f, 0.72f);
		const FLinearColor ContainerTint(0.56f, 0.61f, 0.68f);
		const FLinearColor BatteryTint(0.85f, 0.45f, 0.15f);
		const FLinearColor SolarTint(0.16f, 0.30f, 0.62f);
		const FLinearColor RefinerTint(0.60f, 0.64f, 0.70f);
		const FLinearColor AssemblerTint(0.95f, 0.45f, 0.14f);

		// ------------------------------------------------------------------ 16 construction blocks (wood + stone)
		struct FStructSpec
		{
			const TCHAR* Suffix;       // id suffix and mesh suffix: SM_Con_<wood|stone>_<Suffix>
			EExoBlockFamily Family;
			const TCHAR* WoodIcon;
			const TCHAR* StoneIcon;
			const TCHAR* RuName;
			const TCHAR* EnName;
			const TCHAR* RuDesc;
			const TCHAR* EnDesc;
			const TCHAR* StoneRuName;
			const TCHAR* StoneEnName;
			const TCHAR* StoneRuDesc;
			const TCHAR* StoneEnDesc;
			int32 WoodBigPlank;
			int32 WoodBigStick;
			int32 WoodSmallPlank;
			int32 WoodSmallStick;
			int32 StoneBig;
			int32 StoneSmall;
		};
		static const FStructSpec Structs[] = {
			{ TEXT("block"), EExoBlockFamily::Block, TEXT("block_wood"), TEXT("block_stone"),
				TEXT("Деревянный блок"), TEXT("Wooden Block"),
				TEXT("Куб 1×1 м из толстых досок в раме со стальными скобами. Универсальный строительный материал."),
				TEXT("1×1 m cube of thick planks in a post-and-beam frame with iron straps. A versatile building material."),
				TEXT("Каменный блок"), TEXT("Stone Block"),
				TEXT("Куб 1×1 м из каменной кладки на растворе с перевязкой швов и железными связями."),
				TEXT("1×1 m cube of mortared masonry with staggered joints and iron ties."),
				4, 0, 2, 0, 12, 4 },
			{ TEXT("wall"), EExoBlockFamily::Wall, TEXT("wall_wood"), TEXT("wall_stone"),
				TEXT("Деревянная стена"), TEXT("Wooden Wall"),
				TEXT("Тонкая стена 18 см: вертикальные доски, стойки и диагональные укосы."),
				TEXT("18 cm thin wall: vertical planks, posts and diagonal braces."),
				TEXT("Каменная стена"), TEXT("Stone Wall"),
				TEXT("Тонкая каменная стена 18 см: кладка на растворе с металлическими анкерами."),
				TEXT("18 cm thin masonry wall with mortar joints and metal anchors."),
				4, 0, 2, 0, 12, 4 },
			{ TEXT("floor"), EExoBlockFamily::Floor, TEXT("floor_wood"), TEXT("floor_stone"),
				TEXT("Деревянный пол"), TEXT("Wooden Floor"),
				TEXT("Плита пола 16 см: доски на лагах в венцовой обвязке."),
				TEXT("16 cm floor slab: planks on joists inside a rim frame."),
				TEXT("Каменная плита пола"), TEXT("Stone Floor"),
				TEXT("Плита пола 16 см: каменные плиты в металлическом обрамлении."),
				TEXT("16 cm stone slab floor in a metal edge frame."),
				4, 0, 2, 0, 12, 4 },
			{ TEXT("ceiling"), EExoBlockFamily::Ceiling, TEXT("ceiling_wood"), TEXT("ceiling_stone"),
				TEXT("Деревянный потолок"), TEXT("Wooden Ceiling"),
				TEXT("Потолочная плита 16 см с выступающими балками."),
				TEXT("16 cm ceiling slab with exposed hanging beams."),
				TEXT("Каменный потолок"), TEXT("Stone Ceiling"),
				TEXT("Потолочная плита 16 см: каменная кладка с выступающими балками."),
				TEXT("16 cm stone ceiling slab with exposed beams."),
				4, 0, 2, 0, 12, 4 },
			{ TEXT("corner"), EExoBlockFamily::Corner, TEXT("corner_wood"), TEXT("corner_stone"),
				TEXT("Деревянная стойка"), TEXT("Wooden Corner Post"),
				TEXT("Угловая стойка 25×25×100 см с железными бандажами и болтами."),
				TEXT("25×25×100 cm corner post with iron bands and bolts."),
				TEXT("Каменная угловая стойка"), TEXT("Stone Corner Post"),
				TEXT("Угловая каменная стойка 25×25×100 см с железными бандажами."),
				TEXT("25×25×100 cm stone corner post with iron bands."),
				3, 1, 1, 1, 8, 4 },
			{ TEXT("stairs"), EExoBlockFamily::Stairs, TEXT("stairs_wood"), TEXT("stairs_stone"),
				TEXT("Деревянные ступени"), TEXT("Wooden Stairs"),
				TEXT("Четыре ступени 25 см с противоскользящими накладками."),
				TEXT("Four 25 cm steps with anti-slip strips."),
				TEXT("Каменные ступени"), TEXT("Stone Stairs"),
				TEXT("Четыре каменные ступени 25 см с металлическими кромками."),
				TEXT("Four 25 cm stone steps with metal edges."),
				3, 1, 1, 1, 10, 4 },
			{ TEXT("slope"), EExoBlockFamily::Slope, TEXT("slope_wood"), TEXT("slope_stone"),
				TEXT("Деревянный пандус"), TEXT("Wooden Slope"),
				TEXT("Наклонный трап-пандус: подъём по оси +X от 2 до 98 см."),
				TEXT("Ramp wedge rising along +X from 2 to 98 cm."),
				TEXT("Каменный пандус"), TEXT("Stone Slope"),
				TEXT("Наклонный каменный пандус: подъём по оси +X от 2 до 98 см."),
				TEXT("Stone ramp wedge rising along +X from 2 to 98 cm."),
				3, 1, 1, 1, 10, 4 },
			{ TEXT("frame"), EExoBlockFamily::Frame, TEXT("frame"), TEXT("frame"),
				TEXT("Деревянный каркас"), TEXT("Wooden Frame"),
				TEXT("Лёгкий каркас из 12 брусьев с железными угловыми башмаками."),
				TEXT("Light scaffold frame of 12 beams with iron corner castings."),
				TEXT("Каменный каркас"), TEXT("Stone Frame"),
				TEXT("Жёсткий каркас из 12 каменных балок с железными угловыми башмаками."),
				TEXT("Sturdy frame of 12 stone beams with iron corner castings."),
				3, 1, 1, 1, 8, 4 },
		};
		for (const FStructSpec& S : Structs)
		{
			// Wood variant
			{
				const FString Id = FString::Printf(TEXT("wood_%s"), S.Suffix);
				const FString MeshName = FString::Printf(TEXT("SM_Con_wood_%s"), S.Suffix);
				FExoBlockDef Def = MakeBase(*Id, S.RuName, S.EnName, S.RuDesc, S.EnDesc, EExoBlockCategory::Wood, S.Family,
					*MeshName, S.WoodIcon, WoodTint);
				Def.SizeCellsBig = FIntVector(1, 1, 1);
				Def.SizeCellsSmall = FIntVector(1, 1, 1);
				SetCost(Def.CostBig, { { TEXT("plank"), S.WoodBigPlank }, { TEXT("stick"), S.WoodBigStick } });
				SetCost(Def.CostSmall, { { TEXT("plank"), S.WoodSmallPlank }, { TEXT("stick"), S.WoodSmallStick } });
				AddDef(MoveTemp(Def));
			}
			// Stone variant
			{
				const FString Id = FString::Printf(TEXT("stone_%s"), S.Suffix);
				const FString MeshName = FString::Printf(TEXT("SM_Con_stone_%s"), S.Suffix);
				FExoBlockDef Def = MakeBase(*Id, S.StoneRuName, S.StoneEnName, S.StoneRuDesc, S.StoneEnDesc, EExoBlockCategory::Stone, S.Family,
					*MeshName, S.StoneIcon, StoneTint);
				Def.SizeCellsBig = FIntVector(1, 1, 1);
				Def.SizeCellsSmall = FIntVector(1, 1, 1);
				SetCost(Def.CostBig, { { TEXT("stone"), S.StoneBig } });
				SetCost(Def.CostSmall, { { TEXT("stone"), S.StoneSmall } });
				AddDef(MoveTemp(Def));
			}
		}

		// ------------------------------------------------------------------ functional devices (physical sizes on both grids)
		// conveyor: 1 m pipe on the big grid, 0.25 m pipe segment on the small grid -> cells (1,1,1) on both grids.
		{
			FExoBlockDef Def = MakeBase(TEXT("conveyor"), TEXT("Конвейерная труба"), TEXT("Conveyor Pipe"),
				TEXT("Труба с фланцами для транспортировки предметов между блоками и машинами."),
				TEXT("Flanged tube that moves items between blocks and machines."),
				EExoBlockCategory::Functional, EExoBlockFamily::Pipe, TEXT("SM_Con_pipe"), TEXT("pipe"), PipeTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			SetCost(Def.CostBig, { { TEXT("frame"), 2 }, { TEXT("iron_ingot"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("frame"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.bIsPipe = true;
			AddDef(MoveTemp(Def));
		}
		// container: 1 m cube on both grids (1x1x1 big cells / 4x4x4 small cells), 27 storage slots, default filter All.
		{
			FExoBlockDef Def = MakeBase(TEXT("container"), TEXT("Контейнер"), TEXT("Container"),
				TEXT("Грузовой контейнер на 27 слотов с фильтром предметов и запираемыми дверцами."),
				TEXT("Cargo container with 27 slots, an item filter and lockable doors."),
				EExoBlockCategory::Functional, EExoBlockFamily::Container, TEXT("SM_Con_container"), TEXT("container"), ContainerTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			SetCost(Def.CostBig, { { TEXT("frame"), 4 }, { TEXT("plank"), 4 }, { TEXT("iron_ingot"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("frame"), 4 }, { TEXT("plank"), 4 }, { TEXT("iron_ingot"), 2 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = true;
			Def.InputSlots = 27;
			Def.OutputSlots = 0;
			Def.DefaultFilter = EExoItemFilter::All;
			AddDef(MoveTemp(Def));
		}
		// battery_large: 1 m industrial battery (1x1x1 big cells / 4x4x4 small cells), 2000 Wh, 500 W charge/discharge.
		{
			FExoBlockDef Def = MakeBase(TEXT("battery_large"), TEXT("Большой аккумулятор"), TEXT("Large Battery"),
				TEXT("Промышленный накопитель 2000 Вт·ч: заряд и разряд до 500 Вт."),
				TEXT("Industrial storage battery: 2000 Wh, charge and discharge up to 500 W."),
				EExoBlockCategory::Functional, EExoBlockFamily::Battery, TEXT("SM_Con_battery_large"), TEXT("battery_large"), BatteryTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			SetCost(Def.CostBig, { { TEXT("iron_ingot"), 4 }, { TEXT("copper_ingot"), 4 }, { TEXT("wire"), 2 }, { TEXT("frame"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("iron_ingot"), 4 }, { TEXT("copper_ingot"), 4 }, { TEXT("wire"), 2 }, { TEXT("frame"), 2 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresPower = true;
			Def.PowerCapWh = 2000.0f;
			Def.MaxChargeW = 500.0f;
			Def.MaxDischargeW = 500.0f;
			AddDef(MoveTemp(Def));
		}
		// battery_small: 0.25 x 0.25 x 0.5 m pack (mesh authored at 25x25x50 cm inside the 1 m big cell; 1x1x2 small cells).
		{
			FExoBlockDef Def = MakeBase(TEXT("battery_small"), TEXT("Малый аккумулятор"), TEXT("Small Battery"),
				TEXT("Компактный аккумулятор 250 Вт·ч: заряд и разряд до 80 Вт."),
				TEXT("Compact battery pack: 250 Wh, charge and discharge up to 80 W."),
				EExoBlockCategory::Functional, EExoBlockFamily::Battery, TEXT("SM_Con_battery_small"), TEXT("battery_small"), BatteryTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 2);
			SetCost(Def.CostBig, { { TEXT("iron_ingot"), 1 }, { TEXT("copper_ingot"), 2 }, { TEXT("wire"), 1 }, { TEXT("frame"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("iron_ingot"), 1 }, { TEXT("copper_ingot"), 2 }, { TEXT("wire"), 1 }, { TEXT("frame"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresPower = true;
			Def.PowerCapWh = 250.0f;
			Def.MaxChargeW = 80.0f;
			Def.MaxDischargeW = 80.0f;
			AddDef(MoveTemp(Def));
		}
		// solar_panel: 2 x 1 m panel (2x1x1 big cells / 8x4x1 small cells), 500 W peak.
		{
			FExoBlockDef Def = MakeBase(TEXT("solar_panel"), TEXT("Солнечная панель"), TEXT("Solar Panel"),
				TEXT("Панель 2×1 м с кремниевыми элементами: до 500 Вт при полном освещении."),
				TEXT("2×1 m photovoltaic panel: up to 500 W at full sunlight."),
				EExoBlockCategory::Functional, EExoBlockFamily::Solar, TEXT("SM_Con_solar_panel"), TEXT("solar"), SolarTint);
			Def.SizeCellsBig = FIntVector(2, 1, 1);
			Def.SizeCellsSmall = FIntVector(8, 4, 1);
			SetCost(Def.CostBig, { { TEXT("frame"), 4 }, { TEXT("copper_ingot"), 6 }, { TEXT("circuit"), 2 }, { TEXT("wire"), 4 } });
			SetCost(Def.CostSmall, { { TEXT("frame"), 4 }, { TEXT("copper_ingot"), 6 }, { TEXT("circuit"), 2 }, { TEXT("wire"), 4 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bGeneratesPower = true;
			Def.PowerPeakW = 500.0f;
			AddDef(MoveTemp(Def));
		}
		// refiner: 2 x 1 x 1 m machine (2x1x1 big cells / 8x4x4 small cells), 40 W, 6 input / 4 output slots,
		// explicit item ports: input on the back face (-X), output on the front face (+X).
		{
			FExoBlockDef Def = MakeBase(TEXT("refiner"), TEXT("Обогатитель"), TEXT("Refiner"),
				TEXT("Переплавляет руду в слитки. Вход предметов сзади (−X), выход спереди (+X). Потребляет 40 Вт."),
				TEXT("Smelts ore into ingots. Item input on the back (−X), output on the front (+X). Draws 40 W."),
				EExoBlockCategory::Functional, EExoBlockFamily::Refiner, TEXT("SM_Con_refiner"), TEXT("refiner"), RefinerTint);
			Def.SizeCellsBig = FIntVector(2, 1, 1);
			Def.SizeCellsSmall = FIntVector(8, 4, 4);
			SetCost(Def.CostBig, { { TEXT("frame"), 4 }, { TEXT("iron_ingot"), 6 }, { TEXT("copper_ingot"), 4 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("frame"), 4 }, { TEXT("iron_ingot"), 6 }, { TEXT("copper_ingot"), 4 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = true;
			Def.bConsumesPower = true;
			Def.PowerUseW = 40.0f;
			Def.InputSlots = 6;
			Def.OutputSlots = 4;
			// Big grid (2x1x1 cells): input -X at min cell, output +X at the far cell.
			AddPort(Def, FIntVector(0, 0, 0), FIntVector(-1, 0, 0), /*bInput*/ true, /*bOutput*/ false);
			AddPort(Def, FIntVector(1, 0, 0), FIntVector(1, 0, 0), /*bInput*/ false, /*bOutput*/ true);
			// Small grid (8x4x4 cells): same physical faces (cells 0 and 7 along X).
			AddPort(Def, FIntVector(0, 0, 0), FIntVector(-1, 0, 0), /*bInput*/ true, /*bOutput*/ false);
			AddPort(Def, FIntVector(7, 0, 0), FIntVector(1, 0, 0), /*bInput*/ false, /*bOutput*/ true);
			AddDef(MoveTemp(Def));
		}
		// assembler: 2 x 1 x 1 m machine (2x1x1 big cells / 8x4x4 small cells), 60 W, 8 input / 4 output slots, queue.
		{
			FExoBlockDef Def = MakeBase(TEXT("assembler"), TEXT("Сборщик"), TEXT("Assembler"),
				TEXT("Изготавливает компоненты по очереди рецептов. Вход предметов сзади (−X), выход спереди (+X). Потребляет 60 Вт."),
				TEXT("Crafts components from a recipe queue. Item input on the back (−X), output on the front (+X). Draws 60 W."),
				EExoBlockCategory::Functional, EExoBlockFamily::Assembler, TEXT("SM_Con_assembler"), TEXT("assembler"), AssemblerTint);
			Def.SizeCellsBig = FIntVector(2, 1, 1);
			Def.SizeCellsSmall = FIntVector(8, 4, 4);
			SetCost(Def.CostBig, { { TEXT("frame"), 4 }, { TEXT("iron_ingot"), 8 }, { TEXT("copper_ingot"), 4 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("frame"), 4 }, { TEXT("iron_ingot"), 8 }, { TEXT("copper_ingot"), 4 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 2 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = true;
			Def.bConsumesPower = true;
			Def.PowerUseW = 60.0f;
			Def.InputSlots = 8;
			Def.OutputSlots = 4;
			AddPort(Def, FIntVector(0, 0, 0), FIntVector(-1, 0, 0), /*bInput*/ true, /*bOutput*/ false);
			AddPort(Def, FIntVector(1, 0, 0), FIntVector(1, 0, 0), /*bInput*/ false, /*bOutput*/ true);
			AddPort(Def, FIntVector(0, 0, 0), FIntVector(-1, 0, 0), /*bInput*/ true, /*bOutput*/ false);
			AddPort(Def, FIntVector(7, 0, 0), FIntVector(1, 0, 0), /*bInput*/ false, /*bOutput*/ true);
			AddDef(MoveTemp(Def));
		}
	}

	FString PickLoc(const FString& Ru, const FString& En)
	{
		return (ExoLoc::GetLanguage() == EExoLanguage::English && !En.IsEmpty()) ? En : Ru;
	}

	// ------------------------------------------------------------------------------------------------ selftest helpers
	bool CostEquals(const TArray<FExoCraftIngredient>& Cost, std::initializer_list<TPair<const TCHAR*, int32>> Expected)
	{
		if (Cost.Num() != static_cast<int32>(Expected.size()))
		{
			return false;
		}
		for (const TPair<const TCHAR*, int32>& E : Expected)
		{
			bool bFound = false;
			for (const FExoCraftIngredient& Ing : Cost)
			{
				if (Ing.ItemId == FName(E.Key) && Ing.Count == E.Value)
				{
					bFound = true;
					break;
				}
			}
			if (!bFound)
			{
				return false;
			}
		}
		return true;
	}
}

namespace ExoBlocks
{
	void EnsureInit()
	{
		if (GBlockRegistryInitialized)
		{
			return;
		}
		FScopeLock Lock(&GBlockRegistryLock);
		if (GBlockRegistryInitialized)
		{
			return;
		}
		GBlocks.Reset();
		GBlockIndexById.Reset();
		GBlocks.Reserve(24);
		BuildBlockRegistry();
		GBlockRegistryInitialized = true;
	}

	const TArray<FExoBlockDef>& All()
	{
		EnsureInit();
		return GBlocks;
	}

	const FExoBlockDef* Find(FName Id)
	{
		EnsureInit();
		if (Id.IsNone())
		{
			return nullptr;
		}
		const int32* Index = GBlockIndexById.Find(Id);
		return (Index && GBlocks.IsValidIndex(*Index)) ? &GBlocks[*Index] : nullptr;
	}

	FString DisplayName(FName Id)
	{
		if (const FExoBlockDef* Def = Find(Id))
		{
			return PickLoc(Def->NameRu, Def->NameEn);
		}
		return Id.ToString();
	}

	FString Description(FName Id)
	{
		if (const FExoBlockDef* Def = Find(Id))
		{
			return PickLoc(Def->DescRu, Def->DescEn);
		}
		return FString();
	}

	FString CategoryLabel(EExoBlockCategory Category)
	{
		switch (Category)
		{
		case EExoBlockCategory::Wood:       return EXOLOC("Деревянные", "Wood");
		case EExoBlockCategory::Stone:      return EXOLOC("Каменные", "Stone");
		case EExoBlockCategory::Functional: return EXOLOC("Функциональные", "Functional");
		default:                            return EXOLOC("Прочее", "Misc");
		}
	}

	FIntVector SizeCellsFor(const FExoBlockDef& Def, int32 GridKind)
	{
		const FIntVector Size = (GridKind == 0) ? Def.SizeCellsBig : Def.SizeCellsSmall;
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}

	const TArray<FExoCraftIngredient>& CostFor(const FExoBlockDef& Def, int32 GridKind)
	{
		return (GridKind == 0) ? Def.CostBig : Def.CostSmall;
	}

	int32 TotalCostUnits(const TArray<FExoCraftIngredient>& Cost)
	{
		int32 Total = 0;
		for (const FExoCraftIngredient& Ing : Cost)
		{
			Total += FMath::Max(0, Ing.Count);
		}
		return Total;
	}

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Report = [&OutPass, &OutFail](bool bOk, const FString& Line)
		{
			if (bOk) { OutPass.Add(Line); } else { OutFail.Add(Line); }
		};
		auto Check = [&Report](bool bOk, const FString& Line) { Report(bOk, Line); };

		EnsureInit();
		const TArray<FExoBlockDef>& List = All();

		// ---- 1) ids: 23 unique definitions, Find() resolves each + rejects unknown
		{
			int32 Unique = 0;
			int32 FindOk = 0;
			int32 EmptyNames = 0;
			TSet<FName> Seen;
			for (int32 i = 0; i < List.Num(); ++i)
			{
				const FExoBlockDef& D = List[i];
				if (!D.Id.IsNone() && !Seen.Contains(D.Id))
				{
					Seen.Add(D.Id);
					++Unique;
				}
				if (Find(D.Id) == &D)
				{
					++FindOk;
				}
				if (D.NameRu.IsEmpty() || D.NameEn.IsEmpty() || D.DescRu.IsEmpty() || D.DescEn.IsEmpty() || D.NameRu == D.Id.ToString())
				{
					++EmptyNames;
				}
			}
			const bool bUnknown = Find(FName(TEXT("does_not_exist_block"))) == nullptr && Find(NAME_None) == nullptr;
			Report(List.Num() == 23 && Unique == 23 && FindOk == 23 && bUnknown,
				FString::Printf(TEXT("blocks: 23 unique block definitions resolve via Find() and unknown ids return nullptr (%d defs, %d unique, %d resolved)"), List.Num(), Unique, FindOk));
			Report(EmptyNames == 0, FString::Printf(TEXT("blocks: every definition has non-empty RU/EN names and descriptions (%d bad)"), EmptyNames));
		}

		// ---- 2) construction families complete: 8 families x 2 materials, mesh paths SM_Con_{wood,stone}_<family>
		{
			struct FFamSpec { const TCHAR* Suffix; EExoBlockFamily Family; };
			const FFamSpec Fams[] = {
				{ TEXT("block"), EExoBlockFamily::Block }, { TEXT("wall"), EExoBlockFamily::Wall },
				{ TEXT("floor"), EExoBlockFamily::Floor }, { TEXT("ceiling"), EExoBlockFamily::Ceiling },
				{ TEXT("corner"), EExoBlockFamily::Corner }, { TEXT("stairs"), EExoBlockFamily::Stairs },
				{ TEXT("slope"), EExoBlockFamily::Slope }, { TEXT("frame"), EExoBlockFamily::Frame },
			};
			int32 BadFams = 0;
			for (const FFamSpec& F : Fams)
			{
				for (int32 Mat = 0; Mat < 2; ++Mat)
				{
					const FString Id = FString::Printf(TEXT("%s_%s"), Mat == 0 ? TEXT("wood") : TEXT("stone"), F.Suffix);
					const FString MeshName = FString::Printf(TEXT("SM_Con_%s_%s"), Mat == 0 ? TEXT("wood") : TEXT("stone"), F.Suffix);
					const FExoBlockDef* D = Find(FName(*Id));
					const EExoBlockCategory WantCat = (Mat == 0) ? EExoBlockCategory::Wood : EExoBlockCategory::Stone;
					const FString WantMesh = FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), *MeshName, *MeshName);
					if (!D || D->Family != F.Family || D->Category != WantCat || D->MeshCompletePath != WantMesh
						|| D->SizeCellsBig != FIntVector(1, 1, 1) || D->SizeCellsSmall != FIntVector(1, 1, 1)
						|| D->bFunctional || !D->bConductive)
					{
						++BadFams;
					}
				}
			}
			Report(BadFams == 0, FString::Printf(TEXT("blocks: construction families complete — 8 families x 2 materials (1x1x1 cells, conductive, SM_Con_<mat>_<family> mesh, %d bad)"), BadFams));
		}

		// ---- 3) costs: exact wood/stone tables + every ingredient resolves in ExoItems + TotalCostUnits consistent
		{
			int32 BadCosts = 0;
			int32 BadItems = 0;
			int32 BadUnits = 0;
			int32 BadFamilies = 0;
			auto Expect = [&BadCosts](const TCHAR* Id, int32 GridKind, std::initializer_list<TPair<const TCHAR*, int32>> Cost)
			{
				const FExoBlockDef* D = Find(FName(Id));
				if (!D || !CostEquals(CostFor(*D, GridKind), Cost))
				{
					++BadCosts;
				}
			};
			// wood simple pieces: 4 plank big / 2 plank small; stairs/slope/corner/frame: 3 plank + 1 stick / 1 plank + 1 stick
			for (const TCHAR* S : { TEXT("block"), TEXT("wall"), TEXT("floor"), TEXT("ceiling") })
			{
				const FExoBlockDef* D = Find(FName(*FString::Printf(TEXT("wood_%s"), S)));
				if (!D || D->Category != EExoBlockCategory::Wood || D->Family == EExoBlockFamily::Frame) { ++BadFamilies; }
				Expect(*FString::Printf(TEXT("wood_%s"), S), 0, { { TEXT("plank"), 4 } });
				Expect(*FString::Printf(TEXT("wood_%s"), S), 1, { { TEXT("plank"), 2 } });
				Expect(*FString::Printf(TEXT("stone_%s"), S), 0, { { TEXT("stone"), 12 } });
				Expect(*FString::Printf(TEXT("stone_%s"), S), 1, { { TEXT("stone"), 4 } });
			}
			for (const TCHAR* S : { TEXT("stairs"), TEXT("slope"), TEXT("corner"), TEXT("frame") })
			{
				Expect(*FString::Printf(TEXT("wood_%s"), S), 0, { { TEXT("plank"), 3 }, { TEXT("stick"), 1 } });
				Expect(*FString::Printf(TEXT("wood_%s"), S), 1, { { TEXT("plank"), 1 }, { TEXT("stick"), 1 } });
				Expect(*FString::Printf(TEXT("stone_%s"), S), 1, { { TEXT("stone"), 4 } });
				const FExoBlockDef* StoneD = Find(FName(*FString::Printf(TEXT("stone_%s"), S)));
				const int32 BigStone = StoneD ? TotalCostUnits(StoneD->CostBig) : -1;
				if (!StoneD || StoneD->CostBig.Num() != 1 || StoneD->CostBig[0].ItemId != FName(TEXT("stone")) || BigStone < 8 || BigStone > 10)
				{
					++BadCosts;
				}
			}
			// functional costs
			Expect(TEXT("conveyor"), 0, { { TEXT("frame"), 2 }, { TEXT("iron_ingot"), 1 } });
			Expect(TEXT("conveyor"), 1, { { TEXT("frame"), 1 } });
			for (int32 Grid = 0; Grid < 2; ++Grid)
			{
				Expect(TEXT("container"), Grid, { { TEXT("frame"), 4 }, { TEXT("plank"), 4 }, { TEXT("iron_ingot"), 2 } });
				Expect(TEXT("battery_large"), Grid, { { TEXT("iron_ingot"), 4 }, { TEXT("copper_ingot"), 4 }, { TEXT("wire"), 2 }, { TEXT("frame"), 2 } });
				Expect(TEXT("battery_small"), Grid, { { TEXT("iron_ingot"), 1 }, { TEXT("copper_ingot"), 2 }, { TEXT("wire"), 1 }, { TEXT("frame"), 1 } });
				Expect(TEXT("solar_panel"), Grid, { { TEXT("frame"), 4 }, { TEXT("copper_ingot"), 6 }, { TEXT("circuit"), 2 }, { TEXT("wire"), 4 } });
				Expect(TEXT("refiner"), Grid, { { TEXT("frame"), 4 }, { TEXT("iron_ingot"), 6 }, { TEXT("copper_ingot"), 4 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 } });
				Expect(TEXT("assembler"), Grid, { { TEXT("frame"), 4 }, { TEXT("iron_ingot"), 8 }, { TEXT("copper_ingot"), 4 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 2 } });
			}
			// every ingredient of every def (both grids) resolves to an item, counts positive, TotalCostUnits matches the sum
			for (const FExoBlockDef& D : List)
			{
				for (int32 Grid = 0; Grid < 2; ++Grid)
				{
					const TArray<FExoCraftIngredient>& Cost = CostFor(D, Grid);
					int32 Sum = 0;
					if (Cost.Num() == 0)
					{
						++BadItems;
					}
					for (const FExoCraftIngredient& Ing : Cost)
					{
						if (Ing.Count <= 0 || Ing.ItemId.IsNone() || ExoItems::Find(Ing.ItemId) == nullptr)
						{
							++BadItems;
						}
						Sum += Ing.Count;
					}
					if (TotalCostUnits(Cost) != Sum || Sum < 1)
					{
						++BadUnits;
					}
				}
			}
			Report(BadCosts == 0 && BadFamilies == 0,
				FString::Printf(TEXT("blocks: cost tables exact — wood 4/2 plank, structural 3 plank+1 stick / 1+1, stone 12/4 and 8-10/4, functional per contract (%d bad costs, %d bad families)"), BadCosts, BadFamilies));
			Report(BadItems == 0 && BadUnits == 0,
				FString::Printf(TEXT("blocks: every cost ingredient resolves in ExoItems (plank/stone/stick/frame/iron_ingot/copper_ingot/wire/circuit/motor/gear registry), counts > 0, TotalCostUnits = sum (%d bad items, %d bad unit sums)"), BadItems, BadUnits));
		}

		// ---- 4) functional flags/params exact, non-functional defs clean
		{
			struct FExpect
			{
				const TCHAR* Id; EExoBlockFamily Family; FIntVector Big; FIntVector Small;
				bool bStoresItems; bool bIsPipe; bool bGen; bool bCon; bool bStoreP;
				float PeakW; float UseW; float CapWh; float MaxChg; float MaxDis;
				int32 InSlots; int32 OutSlots; bool bHasPorts;
			};
			const FExpect Exp[] = {
				{ TEXT("conveyor"), EExoBlockFamily::Pipe, FIntVector(1, 1, 1), FIntVector(1, 1, 1), false, true, false, false, false, 0, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("container"), EExoBlockFamily::Container, FIntVector(1, 1, 1), FIntVector(4, 4, 4), true, false, false, false, false, 0, 0, 0, 0, 0, 27, 0, false },
				{ TEXT("battery_large"), EExoBlockFamily::Battery, FIntVector(1, 1, 1), FIntVector(4, 4, 4), false, false, false, false, true, 0, 0, 2000, 500, 500, 0, 0, false },
				{ TEXT("battery_small"), EExoBlockFamily::Battery, FIntVector(1, 1, 1), FIntVector(1, 1, 2), false, false, false, false, true, 0, 0, 250, 80, 80, 0, 0, false },
				{ TEXT("solar_panel"), EExoBlockFamily::Solar, FIntVector(2, 1, 1), FIntVector(8, 4, 1), false, false, true, false, false, 500, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("refiner"), EExoBlockFamily::Refiner, FIntVector(2, 1, 1), FIntVector(8, 4, 4), true, false, false, true, false, 0, 40, 0, 0, 0, 6, 4, true },
				{ TEXT("assembler"), EExoBlockFamily::Assembler, FIntVector(2, 1, 1), FIntVector(8, 4, 4), true, false, false, true, false, 0, 60, 0, 0, 0, 8, 4, true },
			};
			int32 BadFunc = 0;
			int32 FunctionalCount = 0;
			for (const FExoBlockDef& D : List)
			{
				if (D.Category == EExoBlockCategory::Functional)
				{
					++FunctionalCount;
					if (!D.bFunctional || !D.bConductive || D.Ports.Num() % 2 != 0)
					{
						++BadFunc;
					}
				}
				else if (D.bFunctional || !D.bConductive || D.bStoresItems || D.bIsPipe || D.bGeneratesPower || D.bConsumesPower || D.bStoresPower
					|| D.PowerPeakW != 0.0f || D.PowerUseW != 0.0f || D.PowerCapWh != 0.0f || D.MaxChargeW != 0.0f || D.MaxDischargeW != 0.0f
					|| D.InputSlots != 0 || D.OutputSlots != 0 || D.Ports.Num() != 0)
				{
					++BadFunc;
				}
			}
			for (const FExpect& E : Exp)
			{
				const FExoBlockDef* D = Find(FName(E.Id));
				if (!D || D->Category != EExoBlockCategory::Functional || D->Family != E.Family
					|| D->SizeCellsBig != E.Big || D->SizeCellsSmall != E.Small
					|| D->bStoresItems != E.bStoresItems || D->bIsPipe != E.bIsPipe || D->bGeneratesPower != E.bGen
					|| D->bConsumesPower != E.bCon || D->bStoresPower != E.bStoreP
					|| D->PowerPeakW != E.PeakW || D->PowerUseW != E.UseW || D->PowerCapWh != E.CapWh
					|| D->MaxChargeW != E.MaxChg || D->MaxDischargeW != E.MaxDis
					|| D->InputSlots != E.InSlots || D->OutputSlots != E.OutSlots
					|| (D->Ports.Num() > 0) != E.bHasPorts || D->DefaultFilter != EExoItemFilter::All)
				{
					++BadFunc;
				}
			}
			const FExoBlockDef* Cont = Find(FName(TEXT("container")));
			const bool bContainerFilterDefault = Cont && Cont->DefaultFilter == EExoItemFilter::All && Cont->InputSlots == 27 && Cont->OutputSlots == 0;
			Report(FunctionalCount == 7 && BadFunc == 0 && bContainerFilterDefault,
				FString::Printf(TEXT("blocks: 7 functional defs match the contract table (sizes, pipe/store/gen/consume/power flags, solar 500 W, batteries 2000/500/500 + 250/80/80, machines 40/60 W, slots 27/0, 6/4, 8/4, %d bad)"), BadFunc));
		}

		// ---- 5) explicit ports of refiner/assembler: input -X (in only), output +X (out only) for Big and Small grids
		{
			int32 BadPorts = 0;
			for (const TCHAR* Id : { TEXT("refiner"), TEXT("assembler") })
			{
				const FExoBlockDef* D = Find(FName(Id));
				if (!D || D->Ports.Num() == 0)
				{
					++BadPorts;
					continue;
				}
				auto FaceIsValid = [](const FExoPortDef& P, const FIntVector& Size) -> bool
				{
					if (P.CellOffset.X < 0 || P.CellOffset.Y < 0 || P.CellOffset.Z < 0
						|| P.CellOffset.X >= Size.X || P.CellOffset.Y >= Size.Y || P.CellOffset.Z >= Size.Z)
					{
						return false;
					}
					// valid = the cell directly across this face leaves the block footprint (real boundary face)
					const FIntVector N = P.CellOffset + P.Dir;
					return N.X < 0 || N.Y < 0 || N.Z < 0 || N.X >= Size.X || N.Y >= Size.Y || N.Z >= Size.Z;
				};
				int32 Bad = 0;
				for (const FExoPortDef& P : D->Ports)
				{
					const bool bFlagOk = (P.Dir == FIntVector(-1, 0, 0) && P.bInput && !P.bOutput)
						|| (P.Dir == FIntVector(1, 0, 0) && P.bOutput && !P.bInput);
					const bool bAnyGrid = FaceIsValid(P, SizeCellsFor(*D, 0)) || FaceIsValid(P, SizeCellsFor(*D, 1));
					if (!bFlagOk || !bAnyGrid)
					{
						++Bad;
					}
				}
				for (int32 Grid = 0; Grid < 2; ++Grid)
				{
					const FIntVector Size = SizeCellsFor(*D, Grid);
					bool bHasIn = false;
					bool bHasOut = false;
					for (const FExoPortDef& P : D->Ports)
					{
						if (!FaceIsValid(P, Size))
						{
							continue;
						}
						if (P.Dir == FIntVector(-1, 0, 0) && P.bInput && !P.bOutput)
						{
							bHasIn = true;
						}
						if (P.Dir == FIntVector(1, 0, 0) && P.bOutput && !P.bInput)
						{
							bHasOut = true;
						}
					}
					if (!bHasIn || !bHasOut)
					{
						++Bad;
					}
				}
				if (Bad != 0)
				{
					++BadPorts;
				}
			}
			int32 DefaultPortDefs = 0;
			for (const TCHAR* Id : { TEXT("conveyor"), TEXT("container"), TEXT("battery_large"), TEXT("battery_small"), TEXT("solar_panel") })
			{
				const FExoBlockDef* D = Find(FName(Id));
				if (D && D->Ports.Num() == 0)
				{
					++DefaultPortDefs;
				}
			}
			Report(BadPorts == 0 && DefaultPortDefs == 5,
				FString::Printf(TEXT("blocks: refiner/assembler explicit ports — input on -X (in only) + output on +X (out only) for Big and Small grids; conveyor/container/batteries/solar keep default all-face ports (%d bad, %d default)"), BadPorts, DefaultPortDefs));
		}

		// ---- 6) icon ids exact + material/mesh path contracts
		{
			struct FIconSpec { const TCHAR* Id; const TCHAR* Icon; };
			const FIconSpec Icons[] = {
				{ TEXT("wood_block"), TEXT("block_wood") }, { TEXT("wood_wall"), TEXT("wall_wood") }, { TEXT("wood_floor"), TEXT("floor_wood") },
				{ TEXT("wood_ceiling"), TEXT("ceiling_wood") }, { TEXT("wood_corner"), TEXT("corner_wood") }, { TEXT("wood_stairs"), TEXT("stairs_wood") },
				{ TEXT("wood_slope"), TEXT("slope_wood") }, { TEXT("wood_frame"), TEXT("frame") },
				{ TEXT("stone_block"), TEXT("block_stone") }, { TEXT("stone_wall"), TEXT("wall_stone") }, { TEXT("stone_floor"), TEXT("floor_stone") },
				{ TEXT("stone_ceiling"), TEXT("ceiling_stone") }, { TEXT("stone_corner"), TEXT("corner_stone") }, { TEXT("stone_stairs"), TEXT("stairs_stone") },
				{ TEXT("stone_slope"), TEXT("slope_stone") }, { TEXT("stone_frame"), TEXT("frame") },
				{ TEXT("conveyor"), TEXT("pipe") }, { TEXT("container"), TEXT("container") }, { TEXT("battery_large"), TEXT("battery_large") },
				{ TEXT("battery_small"), TEXT("battery_small") }, { TEXT("solar_panel"), TEXT("solar") }, { TEXT("refiner"), TEXT("refiner") },
				{ TEXT("assembler"), TEXT("assembler") },
			};
			int32 BadIcons = 0;
			int32 BadPaths = 0;
			for (const FIconSpec& I : Icons)
			{
				const FExoBlockDef* D = Find(FName(I.Id));
				if (!D || D->IconId != FName(I.Icon))
				{
					++BadIcons;
				}
			}
			for (const FExoBlockDef& D : List)
			{
				// expected: /Game/Construction/Meshes/<Leaf>.<Leaf> with <Leaf> = SM_Con_*
				int32 Slash = INDEX_NONE;
				if (!D.MeshCompletePath.FindLastChar(TEXT('/'), Slash))
				{
					++BadPaths;
					continue;
				}
				const FString Dir = D.MeshCompletePath.Left(Slash);
				const FString LeafPath = D.MeshCompletePath.Mid(Slash + 1);
				FString Leaf = LeafPath;
				FString ObjName;
				if (LeafPath.Split(TEXT("."), &Leaf, &ObjName))
				{
					if (Leaf != ObjName)
					{
						++BadPaths;
					}
				}
				if (Dir != FString(GMeshDir) || !Leaf.StartsWith(TEXT("SM_Con_")) || Leaf.Len() <= 7
					|| D.PartialMaterialPath != FString(TEXT("/Game/Construction/Materials/M_Con_GreyClay.M_Con_GreyClay"))
					|| D.FrameMaterialPath != FString(TEXT("/Game/Construction/Materials/M_Con_FrameGhost.M_Con_FrameGhost")))
				{
					++BadPaths;
				}
			}
			Report(BadIcons == 0 && BadPaths == 0,
				FString::Printf(TEXT("blocks: exact icon ids for all 23 blocks, FrameGhost/GreyClay material paths, complete meshes under /Game/Construction/Meshes/SM_Con_* (%d bad icons, %d bad paths)"), BadIcons, BadPaths));
		}

		// ---- 7) lookup helpers: DisplayName / Description / CategoryLabel, grid-kind dispatch
		{
			int32 EmptyLoc = 0;
			for (const FExoBlockDef& D : List)
			{
				if (DisplayName(D.Id).IsEmpty() || Description(D.Id).IsEmpty())
				{
					++EmptyLoc;
				}
			}
			if (CategoryLabel(EExoBlockCategory::Wood).IsEmpty() || CategoryLabel(EExoBlockCategory::Stone).IsEmpty() || CategoryLabel(EExoBlockCategory::Functional).IsEmpty())
			{
				++EmptyLoc;
			}
			const bool bFallback = DisplayName(FName(TEXT("unknown_block"))) == TEXT("unknown_block") && Description(FName(TEXT("unknown_block"))).IsEmpty();
			const FExoBlockDef* Ref = Find(FName(TEXT("refiner")));
			const bool bDispatch = Ref && SizeCellsFor(*Ref, 0) == FIntVector(2, 1, 1) && SizeCellsFor(*Ref, 1) == FIntVector(8, 4, 4)
				&& &CostFor(*Ref, 0) == &Ref->CostBig && &CostFor(*Ref, 1) == &Ref->CostSmall && TotalCostUnits(Ref->CostBig) == 17;
			Report(EmptyLoc == 0 && bFallback && bDispatch,
				FString::Printf(TEXT("blocks: localized DisplayName/Description/CategoryLabel non-empty, unknown ids fall back to the id, SizeCellsFor/CostFor dispatch by grid kind (0 Big, 1 Small, %d bad)"), EmptyLoc));
		}
	}
}
