// ExoWorld Stage 5 — construction & functional block registry (data only; no UI code).
// Agent BLOCKS. Definitions follow STAGE_5_ARCHITECTURE.md §4:
//   - 16 construction blocks: wood & stone x {block, wall, floor, ceiling, corner, stairs, slope, frame}
//   - 7 functional devices: conveyor (pipe), container, battery_large, battery_small, solar_panel, refiner, assembler
// Complete meshes live under /Game/Construction/Meshes (imported by Scripts/construction/import_construction_assets.py);
// every complete mesh carries its own PBR material instances, partial (grey) and frame (ghost) stages use the two masters.
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoStructureLights.h"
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
			// Stage 5.4 physical properties: dry mass kg and displacement volume cm^3 (real outer bbox / envelope).
			// Wood densities ~0.15-0.25 g/cm^3 (floats); stone >= ~1.2-1.8 g/cm^3 (block/wall/floor/ceiling/corner sink).
			float WoodMassKg;
			float WoodVolCm3;
			float StoneMassKg;
			float StoneVolCm3;
		};
		static const FStructSpec Structs[] = {
			{ TEXT("block"), EExoBlockFamily::Block, TEXT("block_wood"), TEXT("block_stone"),
				TEXT("Деревянный блок"), TEXT("Wooden Block"),
				TEXT("Куб 1×1 м из толстых досок в раме со стальными скобами. Универсальный строительный материал."),
				TEXT("1×1 m cube of thick planks in a post-and-beam frame with iron straps. A versatile building material."),
				TEXT("Каменный блок"), TEXT("Stone Block"),
				TEXT("Куб 1×1 м из каменной кладки на растворе с перевязкой швов и железными связями."),
				TEXT("1×1 m cube of mortared masonry with staggered joints and iron ties."),
				4, 0, 2, 0, 12, 4, 180.0f, 1000000.0f, 1100.0f, 1000000.0f },
			{ TEXT("wall"), EExoBlockFamily::Wall, TEXT("wall_wood"), TEXT("wall_stone"),
				TEXT("Деревянная стена"), TEXT("Wooden Wall"),
				TEXT("Тонкая стена 18 см: вертикальные доски, стойки и диагональные укосы."),
				TEXT("18 cm thin wall: vertical planks, posts and diagonal braces."),
				TEXT("Каменная стена"), TEXT("Stone Wall"),
				TEXT("Тонкая каменная стена 18 см: кладка на растворе с металлическими анкерами."),
				TEXT("18 cm thin masonry wall with mortar joints and metal anchors."),
				4, 0, 2, 0, 12, 4, 45.0f, 180000.0f, 330.0f, 180000.0f },
			{ TEXT("floor"), EExoBlockFamily::Floor, TEXT("floor_wood"), TEXT("floor_stone"),
				TEXT("Деревянный пол"), TEXT("Wooden Floor"),
				TEXT("Плита пола 16 см: доски на лагах в венцовой обвязке."),
				TEXT("16 cm floor slab: planks on joists inside a rim frame."),
				TEXT("Каменная плита пола"), TEXT("Stone Floor"),
				TEXT("Плита пола 16 см: каменные плиты в металлическом обрамлении."),
				TEXT("16 cm stone slab floor in a metal edge frame."),
				4, 0, 2, 0, 12, 4, 35.0f, 160000.0f, 280.0f, 160000.0f },
			{ TEXT("ceiling"), EExoBlockFamily::Ceiling, TEXT("ceiling_wood"), TEXT("ceiling_stone"),
				TEXT("Деревянный потолок"), TEXT("Wooden Ceiling"),
				TEXT("Потолочная плита 16 см с выступающими балками."),
				TEXT("16 cm ceiling slab with exposed hanging beams."),
				TEXT("Каменный потолок"), TEXT("Stone Ceiling"),
				TEXT("Потолочная плита 16 см: каменная кладка с выступающими балками."),
				TEXT("16 cm stone ceiling slab with exposed beams."),
				4, 0, 2, 0, 12, 4, 35.0f, 160000.0f, 280.0f, 160000.0f },
			{ TEXT("corner"), EExoBlockFamily::Corner, TEXT("corner_wood"), TEXT("corner_stone"),
				TEXT("Деревянная стойка"), TEXT("Wooden Corner Post"),
				TEXT("Угловая стойка 25×25×100 см с железными бандажами и болтами."),
				TEXT("25×25×100 cm corner post with iron bands and bolts."),
				TEXT("Каменная угловая стойка"), TEXT("Stone Corner Post"),
				TEXT("Угловая каменная стойка 25×25×100 см с железными бандажами."),
				TEXT("25×25×100 cm stone corner post with iron bands."),
				3, 1, 1, 1, 8, 4, 25.0f, 62500.0f, 120.0f, 62500.0f },
			{ TEXT("stairs"), EExoBlockFamily::Stairs, TEXT("stairs_wood"), TEXT("stairs_stone"),
				TEXT("Деревянные ступени"), TEXT("Wooden Stairs"),
				TEXT("Четыре ступени 25 см с противоскользящими накладками."),
				TEXT("Four 25 cm steps with anti-slip strips."),
				TEXT("Каменные ступени"), TEXT("Stone Stairs"),
				TEXT("Четыре каменные ступени 25 см с металлическими кромками."),
				TEXT("Four 25 cm stone steps with metal edges."),
				3, 1, 1, 1, 10, 4, 110.0f, 500000.0f, 420.0f, 500000.0f },
			{ TEXT("slope"), EExoBlockFamily::Slope, TEXT("slope_wood"), TEXT("slope_stone"),
				TEXT("Деревянный пандус"), TEXT("Wooden Slope"),
				TEXT("Наклонный трап-пандус: подъём по оси +X от 2 до 98 см."),
				TEXT("Ramp wedge rising along +X from 2 to 98 cm."),
				TEXT("Каменный пандус"), TEXT("Stone Slope"),
				TEXT("Наклонный каменный пандус: подъём по оси +X от 2 до 98 см."),
				TEXT("Stone ramp wedge rising along +X from 2 to 98 cm."),
				3, 1, 1, 1, 10, 4, 100.0f, 500000.0f, 380.0f, 500000.0f },
			{ TEXT("frame"), EExoBlockFamily::Frame, TEXT("frame"), TEXT("frame"),
				TEXT("Деревянный каркас"), TEXT("Wooden Frame"),
				TEXT("Лёгкий каркас из 12 брусьев с железными угловыми башмаками."),
				TEXT("Light scaffold frame of 12 beams with iron corner castings."),
				TEXT("Каменный каркас"), TEXT("Stone Frame"),
				TEXT("Жёсткий каркас из 12 каменных балок с железными угловыми башмаками."),
				TEXT("Sturdy frame of 12 stone beams with iron corner castings."),
				3, 1, 1, 1, 8, 4, 70.0f, 450000.0f, 160.0f, 450000.0f },
		};
		for (const FStructSpec& S : Structs)
		{
			// Wood variant
			{
				const FString Id = FString::Printf(TEXT("wood_%s"), S.Suffix);
				const FString MeshName = FString::Printf(TEXT("SM_Con_wood_%s"), S.Suffix);
				FExoBlockDef Def = MakeBase(*Id, S.RuName, S.EnName, S.RuDesc, S.EnDesc, EExoBlockCategory::Construction, S.Family,
					*MeshName, S.WoodIcon, WoodTint);
				Def.SizeCellsBig = FIntVector(1, 1, 1);
				Def.SizeCellsSmall = FIntVector(1, 1, 1);
				Def.MassKg = S.WoodMassKg;
				Def.BuoyancyVolumeCm3 = S.WoodVolCm3;
				SetCost(Def.CostBig, { { TEXT("plank"), S.WoodBigPlank }, { TEXT("stick"), S.WoodBigStick } });
				SetCost(Def.CostSmall, { { TEXT("plank"), S.WoodSmallPlank }, { TEXT("stick"), S.WoodSmallStick } });
				AddDef(MoveTemp(Def));
			}
			// Stone variant
			{
				const FString Id = FString::Printf(TEXT("stone_%s"), S.Suffix);
				const FString MeshName = FString::Printf(TEXT("SM_Con_stone_%s"), S.Suffix);
				FExoBlockDef Def = MakeBase(*Id, S.StoneRuName, S.StoneEnName, S.StoneRuDesc, S.StoneEnDesc, EExoBlockCategory::Construction, S.Family,
					*MeshName, S.StoneIcon, StoneTint);
				Def.SizeCellsBig = FIntVector(1, 1, 1);
				Def.SizeCellsSmall = FIntVector(1, 1, 1);
				Def.MassKg = S.StoneMassKg;
				Def.BuoyancyVolumeCm3 = S.StoneVolCm3;
				SetCost(Def.CostBig, { { TEXT("stone"), S.StoneBig } });
				SetCost(Def.CostSmall, { { TEXT("stone"), S.StoneSmall } });
				AddDef(MoveTemp(Def));
			}
		}

		// ------------------------------------------------------------------ functional devices (physical sizes on both grids)
		// conveyor: 1 m pipe on the big grid, 0.25 m pipe segment on the small grid -> cells (1,1,1) on both grids.
		// Stage 5.2: explicit ±X ports only (straight pipe; turns need curved pipes).
		{
			FExoBlockDef Def = MakeBase(TEXT("conveyor"), TEXT("Конвейерная труба"), TEXT("Conveyor Pipe"),
				TEXT("Прямая труба с фланцами для транспортировки предметов вдоль оси ±X. Для поворотов используйте угловые трубы."),
				TEXT("Straight flanged pipe that moves items along ±X. Use curved pipes to turn corners."),
				EExoBlockCategory::Storage, EExoBlockFamily::Pipe, TEXT("SM_Con_pipe"), TEXT("pipe"), PipeTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 26.0f;                 // 1 m steel pipe, r=0.11 m (displacement ~0.038 m^3, sealed pipe floats)
			Def.BuoyancyVolumeCm3 = 38000.0f;
			SetCost(Def.CostBig, { { TEXT("frame"), 2 }, { TEXT("iron_ingot"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("frame"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.bIsPipe = true;
			AddPort(Def, FIntVector(0, 0, 0), FIntVector(1, 0, 0), /*bInput*/ true, /*bOutput*/ true);
			AddPort(Def, FIntVector(0, 0, 0), FIntVector(-1, 0, 0), /*bInput*/ true, /*bOutput*/ true);
			AddDef(MoveTemp(Def));
		}
		// container: 1 m cube on both grids (1x1x1 big cells / 4x4x4 small cells), 27 storage slots, default filter All.
		{
			FExoBlockDef Def = MakeBase(TEXT("container"), TEXT("Контейнер"), TEXT("Container"),
				TEXT("Грузовой контейнер на 27 слотов с фильтром предметов и запираемыми дверцами."),
				TEXT("Cargo container with 27 slots, an item filter and lockable doors."),
				EExoBlockCategory::Storage, EExoBlockFamily::Container, TEXT("SM_Con_container"), TEXT("container"), ContainerTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 85.0f;                 // 1 m steel cargo box (displacement 1 m^3 bbox -> floats even loaded lightly)
			Def.BuoyancyVolumeCm3 = 1000000.0f;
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
				EExoBlockCategory::Energy, EExoBlockFamily::Battery, TEXT("SM_Con_battery_large"), TEXT("battery_large"), BatteryTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 190.0f;                // 1 m industrial battery cabinet (1 m^3 bbox)
			Def.BuoyancyVolumeCm3 = 1000000.0f;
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
				EExoBlockCategory::Energy, EExoBlockFamily::Battery, TEXT("SM_Con_battery_small"), TEXT("battery_small"), BatteryTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 2);
			Def.MassKg = 22.0f;                 // 0.25 x 0.25 x 0.5 m pack -> 31,250 cm^3
			Def.BuoyancyVolumeCm3 = 31250.0f;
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
				EExoBlockCategory::Energy, EExoBlockFamily::Solar, TEXT("SM_Con_solar_panel"), TEXT("solar"), SolarTint);
			Def.SizeCellsBig = FIntVector(2, 1, 1);
			Def.SizeCellsSmall = FIntVector(8, 4, 1);
			Def.MassKg = 45.0f;                 // 2 x 1 x 0.25 m panel -> 500,000 cm^3 (thin raft that floats)
			Def.BuoyancyVolumeCm3 = 500000.0f;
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
				EExoBlockCategory::Production, EExoBlockFamily::Refiner, TEXT("SM_Con_refiner"), TEXT("refiner"), RefinerTint);
			Def.SizeCellsBig = FIntVector(2, 1, 1);
			Def.SizeCellsSmall = FIntVector(8, 4, 4);
			Def.MassKg = 420.0f;                // 2 x 1 x 1 m machine (2 m^3 displacement)
			Def.BuoyancyVolumeCm3 = 2000000.0f;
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
				EExoBlockCategory::Production, EExoBlockFamily::Assembler, TEXT("SM_Con_assembler"), TEXT("assembler"), AssemblerTint);
			Def.SizeCellsBig = FIntVector(2, 1, 1);
			Def.SizeCellsSmall = FIntVector(8, 4, 4);
			Def.MassKg = 520.0f;                // 2 x 1 x 1 m machine (2 m^3 displacement)
			Def.BuoyancyVolumeCm3 = 2000000.0f;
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

		// ------------------------------------------------------------------ Stage 5.2 metal construction blocks
		const FLinearColor IronTint(0.55f, 0.58f, 0.63f);
		const FLinearColor TurbineTint(0.86f, 0.90f, 0.95f);
		// iron_sheathing: riveted steel cladding block (construction scale 1x1x1 on both grids).
		{
			FExoBlockDef Def = MakeBase(TEXT("iron_sheathing"), TEXT("Блок железной обшивки"), TEXT("Iron Sheathing Block"),
				TEXT("Куб 1×1 м из клёпаных стальных листов с рамой и рёбрами жёсткости. Прочная металлическая обшивка."),
				TEXT("1×1 m cube of riveted steel plates with frame straps and stiffening ribs. Tough metal cladding."),
				EExoBlockCategory::Construction, EExoBlockFamily::Block, TEXT("SM_Con_iron_sheathing"), TEXT("block_iron"), IronTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 520.0f;                // heavy steel cladding cube (1 m^3)
			Def.BuoyancyVolumeCm3 = 1000000.0f;
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 2 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("fasteners"), 2 } });
			AddDef(MoveTemp(Def));
		}
		// iron_frame: walk-through steel I-beam skeleton (construction scale 1x1x1 on both grids).
		{
			FExoBlockDef Def = MakeBase(TEXT("iron_frame"), TEXT("Блок железного каркаса"), TEXT("Iron Frame Block"),
				TEXT("Каркас 1×1 м из 12 стальных двутавровых балок с угловыми накладками. Сквозной, для лёгких конструкций."),
				TEXT("1×1 m skeleton of 12 steel I-beams with corner gussets. Walk-through, for light structures."),
				EExoBlockCategory::Construction, EExoBlockFamily::Frame, TEXT("SM_Con_iron_frame"), TEXT("frame_iron"), IronTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 160.0f;                // steel I-beam skeleton; 0.5 m^3 effective envelope -> buoyant raft (~0.32 g/cm^3)
			Def.BuoyancyVolumeCm3 = 500000.0f;
			SetCost(Def.CostBig, { { TEXT("metal_pipe"), 2 }, { TEXT("steel_plate"), 1 }, { TEXT("fasteners"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			AddDef(MoveTemp(Def));
		}

		// ------------------------------------------------------------------ Stage 5.2 curved conveyor pipes (metal, bidirectional ports)
		auto AddPipePorts = [](FExoBlockDef& Def, std::initializer_list<FIntVector> Dirs)
		{
			for (const FIntVector& Dir : Dirs)
			{
				AddPort(Def, FIntVector(0, 0, 0), Dir, /*bInput*/ true, /*bOutput*/ true);
			}
		};
		// pipe_corner: +X to +Y elbow.
		{
			FExoBlockDef Def = MakeBase(TEXT("pipe_corner"), TEXT("Угловая труба"), TEXT("Corner Pipe"),
				TEXT("Поворотная труба на 90°: соединяет стороны +X и +Y. Переносит предметы в обоих направлениях."),
				TEXT("90° elbow pipe connecting the +X and +Y faces. Moves items in both directions."),
				EExoBlockCategory::Storage, EExoBlockFamily::Pipe, TEXT("SM_Con_pipe_corner"), TEXT("pipe_corner"), PipeTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 28.0f;                 // 1 m elbow pipe (~0.04 m^3 sealed)
			Def.BuoyancyVolumeCm3 = 40000.0f;
			SetCost(Def.CostBig, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("metal_pipe"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.bIsPipe = true;
			AddPipePorts(Def, { FIntVector(1, 0, 0), FIntVector(0, 1, 0) });
			AddDef(MoveTemp(Def));
		}
		// pipe_t: -X, +X, +Y tee.
		{
			FExoBlockDef Def = MakeBase(TEXT("pipe_t"), TEXT("Т-образная труба"), TEXT("T-Pipe"),
				TEXT("Тройник: соединяет стороны −X, +X и +Y. Переносит предметы в обоих направлениях."),
				TEXT("Tee pipe connecting the −X, +X and +Y faces. Moves items in both directions."),
				EExoBlockCategory::Storage, EExoBlockFamily::Pipe, TEXT("SM_Con_pipe_t"), TEXT("pipe_t"), PipeTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 32.0f;                 // 1 m tee pipe (~0.046 m^3 sealed)
			Def.BuoyancyVolumeCm3 = 46000.0f;
			SetCost(Def.CostBig, { { TEXT("metal_pipe"), 2 }, { TEXT("fasteners"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.bIsPipe = true;
			AddPipePorts(Def, { FIntVector(-1, 0, 0), FIntVector(1, 0, 0), FIntVector(0, 1, 0) });
			AddDef(MoveTemp(Def));
		}
		// pipe_x: four-way cross (-X, +X, -Y, +Y).
		{
			FExoBlockDef Def = MakeBase(TEXT("pipe_x"), TEXT("X-образная труба"), TEXT("Cross Pipe"),
				TEXT("Крестовина: соединяет стороны −X, +X, −Y и +Y. Переносит предметы во всех направлениях."),
				TEXT("Cross pipe connecting the −X, +X, −Y and +Y faces. Moves items in all directions."),
				EExoBlockCategory::Storage, EExoBlockFamily::Pipe, TEXT("SM_Con_pipe_x"), TEXT("pipe_x"), PipeTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 38.0f;                 // 1 m cross pipe (~0.054 m^3 sealed)
			Def.BuoyancyVolumeCm3 = 54000.0f;
			SetCost(Def.CostBig, { { TEXT("metal_pipe"), 2 }, { TEXT("fasteners"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.bIsPipe = true;
			AddPipePorts(Def, { FIntVector(-1, 0, 0), FIntVector(1, 0, 0), FIntVector(0, -1, 0), FIntVector(0, 1, 0) });
			AddDef(MoveTemp(Def));
		}
		// pipe_corner_t: three-way corner (+X, +Y, +Z).
		{
			FExoBlockDef Def = MakeBase(TEXT("pipe_corner_t"), TEXT("Угловая Т-образная труба"), TEXT("Corner T-Pipe"),
				TEXT("Угловой тройник: соединяет стороны +X, +Y и +Z. Переносит предметы между тремя направлениями."),
				TEXT("Corner tee connecting the +X, +Y and +Z faces. Moves items between three directions."),
				EExoBlockCategory::Storage, EExoBlockFamily::Pipe, TEXT("SM_Con_pipe_corner_t"), TEXT("pipe_corner_t"), PipeTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 30.0f;                 // 1 m 3-way corner pipe (~0.042 m^3 sealed)
			Def.BuoyancyVolumeCm3 = 42000.0f;
			SetCost(Def.CostBig, { { TEXT("metal_pipe"), 2 }, { TEXT("fasteners"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.bIsPipe = true;
			AddPipePorts(Def, { FIntVector(1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, 0, 1) });
			AddDef(MoveTemp(Def));
		}

		// ------------------------------------------------------------------ Stage 5.2 functional blocks
		// wind_turbine_small: 1x1x2 m tower (1x1x2 big cells / 4x4x8 small cells), 450 W peak from wind + hub height.
		{
			FExoBlockDef Def = MakeBase(TEXT("wind_turbine_small"), TEXT("Ветрогенератор малый"), TEXT("Small Wind Turbine"),
				TEXT("Ветрогенератор 1×1×2 м: до 450 Вт в зависимости от силы ветра и высоты ротора. Вращает лопасти тем быстрее, чем больше выработка."),
				TEXT("1×1×2 m wind turbine: up to 450 W depending on wind speed and hub height. Blades spin faster with higher output."),
				EExoBlockCategory::Energy, EExoBlockFamily::WindTurbine, TEXT("SM_Con_wind_turbine"), TEXT("block_turbine"), TurbineTint);
			Def.SizeCellsBig = FIntVector(1, 1, 2);
			Def.SizeCellsSmall = FIntVector(4, 4, 8);
			Def.MassKg = 170.0f;                // 1 x 1 x 2 m tower (2 m^3 displacement)
			Def.BuoyancyVolumeCm3 = 2000000.0f;
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("metal_grid"), 2 }, { TEXT("wire"), 1 }, { TEXT("fasteners"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bGeneratesPower = true;
			Def.PowerPeakW = 450.0f;
			Def.RotorMeshPath = MeshAssetPath(TEXT("SM_Con_wind_turbine_rotor"));
			Def.RotorOffsetCm = FVector(85.0, 50.0, 185.0);
			Def.RotorAxis = FVector(1.0, 0.0, 0.0);
			Def.RotorMaxRadPerSec = 9.0f;
			AddDef(MoveTemp(Def));
		}
		// hydro_generator (Stage 5.8, Agent POWER-GEN): large 5 x 3 x 3 m water turbine, BIG GRID ONLY (5 m along the flow axis
		// local +X x 3 m wide x 3 m tall, 45 m^3 bbox). Output = 3000 W peak * (head / 4 m)^1.5 + run-of-river kinetic term;
		// head = water-level difference between the opposite faces along local X (intake -X, outlet +X).
		{
			const FLinearColor HydroTint(0.12f, 0.46f, 0.56f);
			FExoBlockDef Def = MakeBase(TEXT("hydro_generator"), TEXT("Гидрогенератор"), TEXT("Hydro Generator"),
				TEXT("Крупная гидротурбина 5×3×3 м только для большой сетки (1 м): ставится в русло реки или на перепад воды. Вырабатывает энергию от проходящего потока: чем больше разница уровней воды по противоположным сторонам блока (вдоль его локальной оси X — вход −X, выход +X), тем выше выработка. До 3000 Вт при перепаде 4 м; в быстром течении работает и без перепада."),
				TEXT("Large 5×3×3 m hydro turbine for the big (1 m) grid only: place it in a river channel or across a drop. Generates from the water flowing through it: the bigger the water-level difference between its opposite faces (along its local X axis — intake −X, outlet +X), the higher the output. Up to 3000 W at a 4 m head; it also harvests a fast current with no head."),
				EExoBlockCategory::Energy, EExoBlockFamily::HydroTurbine, TEXT("SM_Con_hydro_generator"), TEXT("block_hydro"), HydroTint);
			Def.SizeCellsBig = FIntVector(5, 3, 3);
			Def.SizeCellsSmall = FIntVector(1, 1, 1); // unused: big-grid only
			Def.bBigGridOnly = true;
			Def.MassKg = 3200.0f;               // steel/concrete turbine housing + runner + generator
			Def.BuoyancyVolumeCm3 = 2400000.0f; // open-flow housing: only the shell displaces water (2.4 m^3 < 3.2 m^3 -> sinks)
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 6 }, { TEXT("motor"), 2 }, { TEXT("metal_grid"), 4 }, { TEXT("wire"), 4 }, { TEXT("circuit"), 2 }, { TEXT("fasteners"), 8 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bGeneratesPower = true;
			Def.PowerPeakW = 3000.0f;
			Def.RotorMeshPath = MeshAssetPath(TEXT("SM_Con_hydro_generator_rotor"));
			Def.RotorOffsetCm = FVector(160.0, 150.0, 140.0); // runner hub at the centre of the flow throat (Y 150, Z 140)
			Def.RotorAxis = FVector(1.0, 0.0, 0.0);
			Def.RotorMaxRadPerSec = 6.0f;
			AddDef(MoveTemp(Def));
		}
		// assembler_advanced: 2x1x1 m machine (2x1x1 / 8x4x4 cells), 120 W, 12 input / 6 output slots, regular + rare recipes.
		{
			FExoBlockDef Def = MakeBase(TEXT("assembler_advanced"), TEXT("Продвинутый сборщик"), TEXT("Advanced Assembler"),
				TEXT("Изготавливает все обычные компоненты и 6 редких компонентов для продвинутых механизмов. Вход предметов сзади (−X), выход спереди (+X). Потребляет 120 Вт."),
				TEXT("Crafts every regular component plus 6 rare components for advanced mechanisms. Item input on the back (−X), output on the front (+X). Draws 120 W."),
				EExoBlockCategory::Production, EExoBlockFamily::AssemblerAdvanced, TEXT("SM_Con_assembler_advanced"), TEXT("block_assembler_advanced"), AssemblerTint);
			Def.SizeCellsBig = FIntVector(2, 1, 1);
			Def.SizeCellsSmall = FIntVector(8, 4, 4);
			Def.MassKg = 640.0f;                // 2 x 1 x 1 m machine (2 m^3 displacement)
			Def.BuoyancyVolumeCm3 = 2000000.0f;
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 3 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 }, { TEXT("servo_drive"), 1 }, { TEXT("metal_grid"), 2 }, { TEXT("energy_cell"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("steel_plate"), 3 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 }, { TEXT("servo_drive"), 1 }, { TEXT("metal_grid"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = true;
			Def.bConsumesPower = true;
			Def.PowerUseW = 120.0f;
			Def.InputSlots = 12;
			Def.OutputSlots = 6;
			// Input -X on cells x=0 and x=1 (Big grid 2x1x1: both cells on the back face); output +X on x=1 (Big) / x=7 (Small).
			AddPort(Def, FIntVector(0, 0, 0), FIntVector(-1, 0, 0), /*bInput*/ true, /*bOutput*/ false);
			AddPort(Def, FIntVector(1, 0, 0), FIntVector(-1, 0, 0), /*bInput*/ true, /*bOutput*/ false);
			AddPort(Def, FIntVector(1, 0, 0), FIntVector(1, 0, 0), /*bInput*/ false, /*bOutput*/ true);
			AddPort(Def, FIntVector(7, 0, 0), FIntVector(1, 0, 0), /*bInput*/ false, /*bOutput*/ true);
			AddDef(MoveTemp(Def));
		}
		// base_panel: 1 m cube control terminal (1x1x1 / 4x4x4 cells), opens the base overview UI; no item storage, 0 W.
		{
			FExoBlockDef Def = MakeBase(TEXT("base_panel"), TEXT("Панель управления базой"), TEXT("Base Control Panel"),
				TEXT("Терминал управления базой: обзор инвентарей и энергии, крафт компонентов, права доступа и точка возрождения."),
				TEXT("Base control terminal: inventory and power overview, component crafting, access permissions and respawn point."),
				EExoBlockCategory::Control, EExoBlockFamily::BasePanel, TEXT("SM_Con_base_panel"), TEXT("block_base_panel"), FLinearColor(0.20f, 0.34f, 0.42f));
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 95.0f;                 // 1 m console cabinet (1 m^3 bbox)
			Def.BuoyancyVolumeCm3 = 1000000.0f;
			SetCost(Def.CostBig, { { TEXT("circuit"), 2 }, { TEXT("steel_plate"), 2 }, { TEXT("metal_grid"), 1 }, { TEXT("wire"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("circuit"), 1 }, { TEXT("steel_plate"), 1 }, { TEXT("metal_grid"), 1 }, { TEXT("wire"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.PowerUseW = 0.0f;
			AddDef(MoveTemp(Def));
		}
		// pilot_seat (Stage 5.4): 1 m control seat (1x1x1 / 4x4x4 cells); sit with F, opens the pilot panel. No storage, 0 W.
		{
			FExoBlockDef Def = MakeBase(TEXT("pilot_seat"), TEXT("Кресло пилота"), TEXT("Pilot Seat"),
				TEXT("Кресло управления для подвижных баз, роверов и роботов. [F] — сесть и открыть панель пилота: сводка базы, вес, плавучесть и центр масс. Движители (колёса, гусеницы, ноги) — в следующих обновлениях."),
				TEXT("Control seat for mobile bases, rovers and robots. [F] to sit down and open the pilot panel: base summary, weight, buoyancy and centre of mass. Thrusters (wheels, tracks, legs) are coming in future updates."),
				EExoBlockCategory::Control, EExoBlockFamily::PilotSeat, TEXT("SM_Con_pilot_seat"), TEXT("block_pilot_seat"), FLinearColor(0.72f, 0.30f, 0.10f));
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 85.0f;                 // reinforced seat + pedestal (1 m^3 bbox -> floats)
			Def.BuoyancyVolumeCm3 = 1000000.0f;
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 2 }, { TEXT("circuit"), 1 }, { TEXT("motor"), 1 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("circuit"), 1 }, { TEXT("motor"), 1 }, { TEXT("fasteners"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bStoresItems = false;
			Def.PowerUseW = 0.0f;
			AddDef(MoveTemp(Def));
		}

		// ------------------------------------------------------------------ Stage 5.6 vehicle parts: wheels with suspension + caterpillar tracks
		// Same physical size on both grids (Big 1 m / Small 0.25 m cells): wheel 1x1 / 3x3 / 5x5, track 1x5 / 2x9 / 3x16 (length X, width Y).
		// Attach only by the top mounting face to a structural block above; driven from the Pilot Seat; every tuning parameter
		// (stiffness, clearance, tire pressure/grip, max speed, drive power, steering, direction) is configured in the pilot panel.
		// bConsumesPower = true with PowerUseW = 0: the real draw comes from the vehicle simulation (RequestedPowerW).
		{
			struct FVehSpec
			{
				const TCHAR* Id;
				const TCHAR* Label;       // size label for RU/EN names and descriptions ("1×1", "2×9", ...)
				EExoBlockFamily Family;
				EExoVehiclePart Part;
				FIntVector Big;
				FIntVector Small;
				int32 SizeBlocks;
				int32 WidthBlocks;
				const TCHAR* Mesh;
				const TCHAR* MountMesh;
				const TCHAR* Icon;
				const FLinearColor Tint;
				float MassKg;
				float BuoyancyCm3;
				std::initializer_list<TPair<const TCHAR*, int32>> CostBig;
				std::initializer_list<TPair<const TCHAR*, int32>> CostSmall;
			};
			const FLinearColor WheelTint(0.62f, 0.65f, 0.70f);  // steel grey
			const FLinearColor TrackTint(0.90f, 0.45f, 0.16f);  // orange accent
			static const FVehSpec VehSpecs[] = {
				// wheels: suspension + wheel, diameter = 1/3/5 m (size blocks), width = 1 block equivalent
				{ TEXT("wheel_1x1"), TEXT("1×1"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, FIntVector(1, 1, 1), FIntVector(4, 4, 4), 1, 1,
					TEXT("SM_Con_wheel_1"), TEXT("SM_Con_wheelsusp_1"), TEXT("block_wheel_1x1"), WheelTint, 60.0f, 1000000.0f,
					{ { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("gear"), 2 }, { TEXT("fasteners"), 4 } },
					{ { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("gear"), 1 }, { TEXT("fasteners"), 1 } } },
				{ TEXT("wheel_3x3"), TEXT("3×3"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, FIntVector(3, 3, 3), FIntVector(12, 12, 12), 3, 1,
					TEXT("SM_Con_wheel_3"), TEXT("SM_Con_wheelsusp_3"), TEXT("block_wheel_3x3"), WheelTint, 480.0f, 27000000.0f,
					{ { TEXT("steel_plate"), 6 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 4 }, { TEXT("fasteners"), 8 } },
					{ { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("gear"), 1 }, { TEXT("fasteners"), 2 } } },
				{ TEXT("wheel_5x5"), TEXT("5×5"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, FIntVector(5, 5, 5), FIntVector(20, 20, 20), 5, 1,
					TEXT("SM_Con_wheel_5"), TEXT("SM_Con_wheelsusp_5"), TEXT("block_wheel_5x5"), WheelTint, 1400.0f, 125000000.0f,
					{ { TEXT("steel_plate"), 14 }, { TEXT("motor"), 4 }, { TEXT("servo_drive"), 2 }, { TEXT("gear"), 8 }, { TEXT("fasteners"), 16 }, { TEXT("metal_grid"), 2 } },
					{ { TEXT("steel_plate"), 4 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 2 }, { TEXT("fasteners"), 4 }, { TEXT("metal_grid"), 1 } } },
				// tracks: length = 5/9/16 blocks along X, width = 1/2/3 blocks along Y
				{ TEXT("track_1x5"), TEXT("1×5"), EExoBlockFamily::Track, EExoVehiclePart::Track, FIntVector(5, 1, 1), FIntVector(20, 4, 4), 5, 1,
					TEXT("SM_Con_track_1x5"), TEXT("SM_Con_trackframe_1x5"), TEXT("block_track_1x5"), TrackTint, 520.0f, 5000000.0f,
					{ { TEXT("steel_plate"), 8 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 4 }, { TEXT("fasteners"), 8 }, { TEXT("metal_pipe"), 2 } },
					{ { TEXT("steel_plate"), 3 }, { TEXT("motor"), 1 }, { TEXT("gear"), 1 }, { TEXT("fasteners"), 2 }, { TEXT("metal_pipe"), 1 } } },
				{ TEXT("track_2x9"), TEXT("2×9"), EExoBlockFamily::Track, EExoVehiclePart::Track, FIntVector(9, 2, 1), FIntVector(36, 8, 4), 9, 2,
					TEXT("SM_Con_track_2x9"), TEXT("SM_Con_trackframe_2x9"), TEXT("block_track_2x9"), TrackTint, 1900.0f, 18000000.0f,
					{ { TEXT("steel_plate"), 13 }, { TEXT("motor"), 3 }, { TEXT("servo_drive"), 2 }, { TEXT("gear"), 6 }, { TEXT("fasteners"), 12 }, { TEXT("metal_pipe"), 4 }, { TEXT("metal_grid"), 2 } },
					{ { TEXT("steel_plate"), 4 }, { TEXT("motor"), 1 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 2 }, { TEXT("fasteners"), 4 }, { TEXT("metal_pipe"), 1 } } },
				{ TEXT("track_3x16"), TEXT("3×16"), EExoBlockFamily::Track, EExoVehiclePart::Track, FIntVector(16, 3, 1), FIntVector(64, 12, 4), 16, 3,
					TEXT("SM_Con_track_3x16"), TEXT("SM_Con_trackframe_3x16"), TEXT("block_track_3x16"), TrackTint, 5200.0f, 48000000.0f,
					{ { TEXT("steel_plate"), 20 }, { TEXT("motor"), 6 }, { TEXT("servo_drive"), 4 }, { TEXT("gear"), 10 }, { TEXT("fasteners"), 20 }, { TEXT("metal_pipe"), 6 }, { TEXT("metal_grid"), 4 }, { TEXT("energy_cell"), 1 } },
					{ { TEXT("steel_plate"), 6 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 3 }, { TEXT("fasteners"), 6 }, { TEXT("metal_pipe"), 2 }, { TEXT("metal_grid"), 1 } } },
			};
			for (const FVehSpec& S : VehSpecs)
			{
				const bool bWheel = (S.Part == EExoVehiclePart::Wheel);
				const FString RuName = FString::Printf(TEXT("%s %s"), bWheel ? TEXT("Колесо") : TEXT("Гусеница"), S.Label);
				const FString EnName = FString::Printf(TEXT("%s %s"), bWheel ? TEXT("Wheel") : TEXT("Track"), S.Label);
				const FString RuDesc = bWheel
					? FString::Printf(TEXT("Колесо %s с независимой подвеской. Крепится только верхней монтажной гранью к строительному блоку снизу. Приводится в движение из кресла пилота; все параметры (жёсткость подвески, клиренс, давление в шине и сцепление, максимальная скорость, мощность привода, поворот, направление) настраиваются в панели пилота. Потребляет энергию под нагрузкой."), S.Label)
					: FString::Printf(TEXT("Гусеничный движитель %s. Крепится только верхней монтажной гранью к строительному блоку снизу. Приводится в движение из кресла пилота; все параметры (жёсткость подвески, клиренс, сцепление, максимальная скорость, мощность привода, поворот, направление) настраиваются в панели пилота. Потребляет энергию под нагрузкой."), S.Label);
				const FString EnDesc = bWheel
					? FString::Printf(TEXT("Wheel %s with independent suspension. Attaches only by its top mounting face to a structural block above it. Driven from the Pilot Seat; all parameters (suspension stiffness, ground clearance, tire pressure/grip, max speed, drive power, steering, direction) are configured in the pilot panel. Consumes power under load."), S.Label)
					: FString::Printf(TEXT("Caterpillar track unit %s. Attaches only by its top mounting face to a structural block above it. Driven from the Pilot Seat; all parameters (suspension stiffness, ground clearance, grip, max speed, drive power, steering, direction) are configured in the pilot panel. Consumes power under load."), S.Label);
				FExoBlockDef Def = MakeBase(S.Id, *RuName, *EnName, *RuDesc, *EnDesc, EExoBlockCategory::Movement, S.Family, S.Mesh, S.Icon, S.Tint);
				Def.SizeCellsBig = S.Big;
				Def.SizeCellsSmall = S.Small;
				Def.MassKg = S.MassKg;
				Def.BuoyancyVolumeCm3 = S.BuoyancyCm3;
				SetCost(Def.CostBig, S.CostBig);
				SetCost(Def.CostSmall, S.CostSmall);
				Def.bFunctional = true;
				Def.bConductive = true;
				Def.bStoresItems = false;
				Def.bIsPipe = false;
				Def.bGeneratesPower = false;
				Def.bConsumesPower = true;   // consumes power under load; real draw comes from the vehicle simulation
				Def.bStoresPower = false;
				Def.PowerUseW = 0.0f;
				Def.InputSlots = 0;
				Def.OutputSlots = 0;
				Def.VehiclePart = S.Part;
				Def.VehicleSizeBlocks = S.SizeBlocks;
				Def.VehicleWidthBlocks = S.WidthBlocks;
				Def.VehicleMountMeshPath = MeshAssetPath(S.MountMesh);
				AddDef(MoveTemp(Def));
			}
		}

		// ------------------------------------------------------------------ Stage 5.8 glass construction blocks
		// Translucent blocks: the complete meshes carry M_Con_Glass (slot "Glass") + MI_Con_MetalDark (slim steel frame),
		// so the complete stage keeps the mesh's own materials; ExoStructureActor disables shadow casting for the Glass
		// family (light passes through). Collision stays solid (box), partial stage = grey clay, frame stage = ghost.
		const FLinearColor GlassTint(0.62f, 0.88f, 0.90f);
		{
			FExoBlockDef Def = MakeBase(TEXT("glass_block"), TEXT("Стеклянный блок"), TEXT("Glass Block"),
				TEXT("Прозрачный куб 1×1 м из стекла в тонкой стальной раме. Пропускает свет и не отбрасывает тень."),
				TEXT("Transparent 1×1 m glass cube in a slim steel frame. Lets light through and casts no shadow."),
				EExoBlockCategory::Construction, EExoBlockFamily::Glass, TEXT("SM_Con_glass_block"), TEXT("block_glass"), GlassTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 1300.0f;               // 1 m^3 glass cube + steel frame (denser than water -> sinks)
			Def.BuoyancyVolumeCm3 = 1000000.0f;
			SetCost(Def.CostBig, { { TEXT("glass"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("glass"), 1 } });
			AddDef(MoveTemp(Def));
		}
		{
			FExoBlockDef Def = MakeBase(TEXT("glass_wall"), TEXT("Стеклянная стена"), TEXT("Glass Wall"),
				TEXT("Тонкая стеклянная стена 18 см в стальном переплёте. Пропускает свет и не отбрасывает тень."),
				TEXT("18 cm glass wall in a steel frame. Lets light through and casts no shadow."),
				EExoBlockCategory::Construction, EExoBlockFamily::Glass, TEXT("SM_Con_glass_wall"), TEXT("wall_glass"), GlassTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.MassKg = 420.0f;                // 100 x 18 x 100 cm glass slab + frame (~0.18 m^3; sinks)
			Def.BuoyancyVolumeCm3 = 180000.0f;
			SetCost(Def.CostBig, { { TEXT("glass"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("glass"), 1 } });
			AddDef(MoveTemp(Def));
		}

		// ------------------------------------------------------------------ Stage 5.8 powered light blocks (Agent LIGHTS)
		// Mains-powered lights: Family "Light", category Energy. Always on while complete, enabled and powered; the
		// draw (60 W lamp / 400 W spotlight) comes from the structure grid (solar / wind / batteries) through
		// ExoPower::TickStructure. Under-supply dims them proportionally (InPowerW / PowerUseW). Physical 1 m fixture
		// on both grids (1x1x1 big cells / 4x4x4 small cells, mesh scale 1). Complete meshes: /Game/Construction/Meshes/
		// SM_Con_lamp and SM_Con_spotlight (import_light_assets.py); the lens slot uses M_Con_LightEmissive (dim
		// unpowered lens; ExoStructureLights adds the bright glow overlay + real light while powered).
		{
			const FLinearColor LampTint(1.0f, 0.82f, 0.55f);
			FExoBlockDef Def = MakeBase(TEXT("lamp"), TEXT("Лампа"), TEXT("Lamp"),
				TEXT("Потолочный светильник на 60 Вт с тёплым LED-диффузором. Светит, пока к блоку подведено питание; при нехватке энергии тускнеет пропорционально. Отключается переключателем в панели управления [F]."),
				TEXT("60 W ceiling luminaire with a warm LED diffuser. Lit while the block is powered; dims proportionally when the supply falls short. Switch it off/on in the control panel [F]."),
				EExoBlockCategory::Energy, EExoBlockFamily::Light, TEXT("SM_Con_lamp"), TEXT("block_lamp"), LampTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 18.0f;                 // 1 m LED luminaire (steel tray + diffuser + driver)
			Def.BuoyancyVolumeCm3 = 1000000.0f; // 1 m^3 sealed envelope
			SetCost(Def.CostBig, { { TEXT("glass"), 2 }, { TEXT("steel_plate"), 2 }, { TEXT("wire"), 2 }, { TEXT("circuit"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("glass"), 1 }, { TEXT("steel_plate"), 1 }, { TEXT("wire"), 1 }, { TEXT("circuit"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bConsumesPower = true;
			Def.PowerUseW = ExoLights::LampPowerW; // 60 W continuously while enabled and powered
			AddDef(MoveTemp(Def));
		}
		{
			const FLinearColor SpotTint(1.0f, 0.92f, 0.78f);
			FExoBlockDef Def = MakeBase(TEXT("spotlight"), TEXT("Прожектор"), TEXT("Spotlight"),
				TEXT("Мощный прожектор на 400 Вт: узкий луч (30°) вдоль передней грани (+X) на дальние дистанции. Потребляет энергию из сети постройки; при нехватке мощности луч тускнеет пропорционально. Отключается переключателем в панели управления [F]."),
				TEXT("400 W floodlight: a narrow 30° beam along the front face (+X) for long distances. Draws power from the base grid; dims proportionally when the supply falls short. Switch it off/on in the control panel [F]."),
				EExoBlockCategory::Energy, EExoBlockFamily::Light, TEXT("SM_Con_spotlight"), TEXT("block_spotlight"), SpotTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 32.0f;                 // floodlight head + yoke bracket + driver
			Def.BuoyancyVolumeCm3 = 1000000.0f; // 1 m^3 sealed envelope
			SetCost(Def.CostBig, { { TEXT("glass"), 2 }, { TEXT("steel_plate"), 3 }, { TEXT("wire"), 2 }, { TEXT("circuit"), 1 }, { TEXT("metal_grid"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("glass"), 1 }, { TEXT("steel_plate"), 2 }, { TEXT("wire"), 1 }, { TEXT("circuit"), 1 } });
			Def.bFunctional = true;
			Def.bConductive = true;
			Def.bConsumesPower = true;
			Def.PowerUseW = ExoLights::SpotlightPowerW; // 400 W continuously while enabled and powered
			AddDef(MoveTemp(Def));
		}

		// ------------------------------------------------------------------ Stage 6.0 building blocks (Agent BLOCK-GEN)
		// Plates: thin vertical panels (100 x 12 x 100 cm, thickness along Y, centred in the cell). Construction scaling:
		// Big grid 1x1x1 cell (1 m), Small grid 4x4x4 cells (0.25 m panels). Mergeable in XZ wall runs (ExoBlockMerge).
		{
			const FLinearColor PlateWoodTint(0.62f, 0.45f, 0.27f);
			FExoBlockDef Def = MakeBase(TEXT("plate_wood"), TEXT("Деревянная плита"), TEXT("Wood Plate"),
				TEXT("Тонкая деревянная плита 1×1 м (12 см) из шпунтованных досок. Ставится в одной плоскости с другими плитами и стенами и сливается с ними в бесшовную стену."),
				TEXT("Thin 1×1 m wooden plate (12 cm) made of tongue-and-groove planks. Aligns with neighbouring plates and walls and merges with them into a seamless wall."),
				EExoBlockCategory::Construction, EExoBlockFamily::Plate, TEXT("SM_Con_plate_wood"), TEXT("block_plate_wood"), PlateWoodTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 26.0f;                  // 100 x 12 x 100 cm plank panel (~0.12 m^3, floats)
			Def.BuoyancyVolumeCm3 = 120000.0f;
			SetCost(Def.CostBig, { { TEXT("plank"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("plank"), 1 } });
			AddDef(MoveTemp(Def));
		}
		{
			const FLinearColor PlateStoneTint(0.55f, 0.55f, 0.57f);
			FExoBlockDef Def = MakeBase(TEXT("plate_stone"), TEXT("Каменная плита"), TEXT("Stone Plate"),
				TEXT("Тонкая каменная плита 1×1 м (12 см) из тёсаного камня. Ставится в одной плоскости с другими плитами и стенами и сливается с ними в бесшовную стену."),
				TEXT("Thin 1×1 m stone plate (12 cm) of dressed masonry. Aligns with neighbouring plates and walls and merges with them into a seamless wall."),
				EExoBlockCategory::Construction, EExoBlockFamily::Plate, TEXT("SM_Con_plate_stone"), TEXT("block_plate_stone"), PlateStoneTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 265.0f;                 // 0.12 m^3 masonry -> sinks
			Def.BuoyancyVolumeCm3 = 120000.0f;
			SetCost(Def.CostBig, { { TEXT("stone"), 4 } });
			SetCost(Def.CostSmall, { { TEXT("stone"), 2 } });
			AddDef(MoveTemp(Def));
		}
		{
			const FLinearColor PlateMetalTint(0.60f, 0.64f, 0.70f);
			FExoBlockDef Def = MakeBase(TEXT("plate_metal"), TEXT("Металлическая плита"), TEXT("Metal Plate"),
				TEXT("Тонкая стальная плита 1×1 м (12 см) с рёбрами жёсткости и заклёпками. Ставится в одной плоскости с другими плитами и стенами и сливается с ними в бесшовную стену."),
				TEXT("Thin 1×1 m steel plate (12 cm) with stiffening ribs and rivets. Aligns with neighbouring plates and walls and merges with them into a seamless wall."),
				EExoBlockCategory::Construction, EExoBlockFamily::Plate, TEXT("SM_Con_plate_metal"), TEXT("block_plate_metal"), PlateMetalTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 190.0f;                 // steel sandwich panel -> sinks
			Def.BuoyancyVolumeCm3 = 120000.0f;
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 } });
			AddDef(MoveTemp(Def));
		}

		// Doors: 1x1x2 cells on Big (1 x 1 x 2 m), 4x4x8 on Small (0.25 m cell scaling). Complete mesh = static frame,
		// <mesh>_leaf = hinged leaf (pivot at hinge edge). Server open state = Block.bEnabled (false = open, ToggleBlock).
		{
			const FLinearColor DoorWoodTint(0.58f, 0.41f, 0.24f);
			FExoBlockDef Def = MakeBase(TEXT("door_wood"), TEXT("Деревянная дверь"), TEXT("Wood Door"),
				TEXT("Деревянная дверь 1×2 м в бревенчатой коробке. [F] — открыть / закрыть; открытая дверь поворачивается на 100° и не мешает проходу."),
				TEXT("Wooden 1×2 m door in a timber frame. [F] to open / close; the open leaf swings 100° aside and lets you walk through."),
				EExoBlockCategory::Construction, EExoBlockFamily::Door, TEXT("SM_Con_door_wood"), TEXT("block_door_wood"), DoorWoodTint);
			Def.SizeCellsBig = FIntVector(1, 1, 2);
			Def.SizeCellsSmall = FIntVector(4, 4, 8);
			Def.MassKg = 55.0f;                  // frame + leaf (2 m^3 envelope -> floats)
			Def.BuoyancyVolumeCm3 = 2000000.0f;
			SetCost(Def.CostBig, { { TEXT("plank"), 4 }, { TEXT("stick"), 1 }, { TEXT("fasteners"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("plank"), 2 }, { TEXT("stick"), 1 } });
			AddDef(MoveTemp(Def));
		}
		{
			const FLinearColor DoorMetalTint(0.62f, 0.66f, 0.72f);
			FExoBlockDef Def = MakeBase(TEXT("door_metal"), TEXT("Металлическая дверь"), TEXT("Metal Door"),
				TEXT("Стальная дверь 1×2 м в усиленной коробке с рёбрами и оранжевой полосой. [F] — открыть / закрыть; открытая дверь поворачивается на 100° и не мешает проходу."),
				TEXT("Steel 1×2 m door in a reinforced frame with ribs and an orange stripe. [F] to open / close; the open leaf swings 100° aside and lets you walk through."),
				EExoBlockCategory::Construction, EExoBlockFamily::Door, TEXT("SM_Con_door_metal"), TEXT("block_door_metal"), DoorMetalTint);
			Def.SizeCellsBig = FIntVector(1, 1, 2);
			Def.SizeCellsSmall = FIntVector(4, 4, 8);
			Def.MassKg = 130.0f;
			Def.BuoyancyVolumeCm3 = 2000000.0f;
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 3 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 2 } });
			SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("fasteners"), 1 } });
			AddDef(MoveTemp(Def));
		}

		// Garage door: 3x1x3 cells on Big only (3 m wide x 1 m deep x 3 m tall); sectional roll-up leaf (SM_Con_garage_door_leaf).
		{
			const FLinearColor GarageTint(0.48f, 0.53f, 0.60f);
			FExoBlockDef Def = MakeBase(TEXT("garage_door"), TEXT("Гаражные ворота"), TEXT("Garage Door"),
				TEXT("Секционные гаражные ворота 3×3 м в направляющих с приводом и барабаном. Только большая сетка. [F] — поднять / опустить; полотно сворачивается вверх, проём освобождается для прохода."),
				TEXT("3×3 m sectional garage door on tracks with a drive motor and drum. Big grid only. [F] to raise / lower; the leaf rolls up and frees the opening."),
				EExoBlockCategory::Construction, EExoBlockFamily::GarageDoor, TEXT("SM_Con_garage_door"), TEXT("block_garage_door"), GarageTint);
			Def.SizeCellsBig = FIntVector(3, 1, 3);
			Def.SizeCellsSmall = FIntVector(1, 1, 1);
			Def.bBigGridOnly = true;
			Def.MassKg = 420.0f;                 // 3 x 3 m steel sectional door + tracks + motor (9 m^3 envelope -> floats)
			Def.BuoyancyVolumeCm3 = 9000000.0f;
			SetCost(Def.CostBig, { { TEXT("steel_plate"), 8 }, { TEXT("metal_grid"), 4 }, { TEXT("motor"), 1 }, { TEXT("wire"), 2 }, { TEXT("fasteners"), 6 } });
			AddDef(MoveTemp(Def));
		}

		// Window: 1x1x1 framed glazed window (1 m on Big, 0.25 m on Small). Own translucent materials (Glass + MetalDark),
		// no shadow casting; id contains "glass" so the interior lighting probe treats it as sky-transparent.
		{
			const FLinearColor WindowTint(0.62f, 0.88f, 0.90f);
			FExoBlockDef Def = MakeBase(TEXT("glass_window"), TEXT("Окно"), TEXT("Window"),
				TEXT("Окно 1×1 м в стальной раме с переплётом и стеклопакетом. Пропускает свет, не отбрасывает тень, твёрдое для столкновений и герметично для воды."),
				TEXT("1×1 m window in a steel frame with mullions and a glazed pane. Lets light through, casts no shadow, stays solid and watertight."),
				EExoBlockCategory::Construction, EExoBlockFamily::Window, TEXT("SM_Con_glass_window"), TEXT("block_window"), WindowTint);
			Def.SizeCellsBig = FIntVector(1, 1, 1);
			Def.SizeCellsSmall = FIntVector(4, 4, 4);
			Def.MassKg = 95.0f;                  // steel frame + glazing (100 x 20 x 100 cm envelope -> floats)
			Def.BuoyancyVolumeCm3 = 200000.0f;
			SetCost(Def.CostBig, { { TEXT("glass"), 1 }, { TEXT("steel_plate"), 1 } });
			SetCost(Def.CostSmall, { { TEXT("glass"), 1 } });
			AddDef(MoveTemp(Def));
		}

		// Mech devices (Stage 6.0): definitions + meshes only; joint logic/render groups are owned by Agent MECH-JOINTS.
		// Physical 1 m devices on both grids (1x1x1 big cells / 4x4x4 small, mesh scale 1), category Control, conductive.
		{
			const FLinearColor MechTint(0.95f, 0.48f, 0.12f);
			// Rotor: base housing SM_Con_mech_rotor + spinning head SM_Con_mech_rotor_head.
			// Head pivot = cell centre (50,50,50) cm, spin axis = structure/block local +X through the block centre.
			{
				FExoBlockDef Def = MakeBase(TEXT("mech_rotor"), TEXT("Ротор"), TEXT("Rotor"),
					TEXT("Механический ротор (мотор-редуктор) 1×1×1 м: корпус со статором и вращающаяся головка-фланец. Ось вращения — локальная +X через центр блока. Управляется механической логикой (шарниры/поршни/роторы)."),
					TEXT("Mechanical rotor (gear motor) 1×1×1 m: stator housing with a rotating flange head. Spin axis = block-local +X through the block centre. Driven by the mechanical logic (joints/pistons/rotors)."),
					EExoBlockCategory::Control, EExoBlockFamily::Rotor, TEXT("SM_Con_mech_rotor"), TEXT("block_rotor"), MechTint);
				Def.SizeCellsBig = FIntVector(1, 1, 1);
				Def.SizeCellsSmall = FIntVector(4, 4, 4);
				Def.MassKg = 48.0f;
				Def.BuoyancyVolumeCm3 = 1000000.0f;
				SetCost(Def.CostBig, { { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("circuit"), 1 }, { TEXT("wire"), 2 } });
				SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("circuit"), 1 }, { TEXT("wire"), 1 } });
				Def.bFunctional = true;
				Def.bConductive = true;
				Def.RotorMeshPath = MeshAssetPath(TEXT("SM_Con_mech_rotor_head"));
				Def.RotorOffsetCm = FVector(50.0, 50.0, 50.0);
				Def.RotorAxis = FVector(1.0, 0.0, 0.0);
				AddDef(MoveTemp(Def));
			}
			// Piston: actuator housing SM_Con_mech_piston (rod port on the +X face at cell-space (100,50,50)) +
			// rod SM_Con_mech_rod (pivot at rod base (0,0,0), cylinder along +X 0..100 cm, scale X = extension/100).
			{
				FExoBlockDef Def = MakeBase(TEXT("mech_piston"), TEXT("Поршень"), TEXT("Piston"),
					TEXT("Линейный привод-поршень 1×1×1 м: корпус с направляющей втулкой на грани +X (порт штока в точке 100, 50, 50 см) и выдвижной шток. Шток выдвигается вдоль локальной +X. Управляется механической логикой."),
					TEXT("Linear piston actuator 1×1×1 m: housing with a guide collar on the +X face (rod port at cell-space 100, 50, 50 cm) and an extending rod. The rod extends along block-local +X. Driven by the mechanical logic."),
					EExoBlockCategory::Control, EExoBlockFamily::Piston, TEXT("SM_Con_mech_piston"), TEXT("block_piston"), MechTint);
				Def.SizeCellsBig = FIntVector(1, 1, 1);
				Def.SizeCellsSmall = FIntVector(4, 4, 4);
				Def.MassKg = 42.0f;
				Def.BuoyancyVolumeCm3 = 1000000.0f;
				SetCost(Def.CostBig, { { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("wire"), 1 }, { TEXT("fasteners"), 2 } });
				SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("fasteners"), 1 } });
				Def.bFunctional = true;
				Def.bConductive = true;
				Def.RotorMeshPath = MeshAssetPath(TEXT("SM_Con_mech_rod"));
				Def.RotorOffsetCm = FVector(100.0, 50.0, 50.0);
				Def.RotorAxis = FVector(1.0, 0.0, 0.0);
				AddDef(MoveTemp(Def));
			}
			// Hinge: clevis bracket + motor housing SM_Con_mech_hinge + tilting head SM_Con_mech_hinge_head.
			// Head pivot = cell centre (50,50,50) cm, default tilt axis = block-local +Y through the pivot; head face along +X.
			{
				FExoBlockDef Def = MakeBase(TEXT("mech_hinge"), TEXT("Шарнир"), TEXT("Hinge"),
					TEXT("Мотор-шарнир 1×1×1 м: кронштейн-вилка с приводом и поворотная головка-фланец. Ось наклона по умолчанию — локальная +Y через центр блока, головка направлена вдоль +X (наклон вверх/вниз). Управляется механической логикой."),
					TEXT("Motor hinge 1×1×1 m: motorised clevis bracket with a tilting flange head. Default tilt axis = block-local +Y through the block centre, head face along +X (tilts up/down). Driven by the mechanical logic."),
					EExoBlockCategory::Control, EExoBlockFamily::Hinge, TEXT("SM_Con_mech_hinge"), TEXT("block_hinge"), MechTint);
				Def.SizeCellsBig = FIntVector(1, 1, 1);
				Def.SizeCellsSmall = FIntVector(4, 4, 4);
				Def.MassKg = 38.0f;
				Def.BuoyancyVolumeCm3 = 1000000.0f;
				SetCost(Def.CostBig, { { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("fasteners"), 2 }, { TEXT("wire"), 1 } });
				SetCost(Def.CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("fasteners"), 1 } });
				Def.bFunctional = true;
				Def.bConductive = true;
				Def.RotorMeshPath = MeshAssetPath(TEXT("SM_Con_mech_hinge_head"));
				Def.RotorOffsetCm = FVector(50.0, 50.0, 50.0);
				Def.RotorAxis = FVector(0.0, 1.0, 0.0);
				AddDef(MoveTemp(Def));
			}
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
		GBlocks.Reserve(48);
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
		case EExoBlockCategory::Construction: return EXOLOC("Строительные блоки", "Construction blocks");
		case EExoBlockCategory::Storage:      return EXOLOC("Хранение", "Storage");
		case EExoBlockCategory::Production:   return EXOLOC("Производство", "Production");
		case EExoBlockCategory::Energy:       return EXOLOC("Энергия", "Energy");
		case EExoBlockCategory::Control:      return EXOLOC("Управление", "Control");
		case EExoBlockCategory::Movement:     return EXOLOC("Движение", "Movement");
		default:                              return EXOLOC("Прочее", "Misc");
		}
	}

	FIntVector SizeCellsFor(const FExoBlockDef& Def, int32 GridKind)
	{
		if (GridKind != 0 && Def.bBigGridOnly)
		{
			return FIntVector(1, 1, 1); // unused footprint: big-grid-only blocks cannot be placed on the Small grid
		}
		const FIntVector Size = (GridKind == 0) ? Def.SizeCellsBig : Def.SizeCellsSmall;
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}

	bool IsAllowedOnGrid(const FExoBlockDef& Def, int32 GridKind)
	{
		return GridKind == 0 || !Def.bBigGridOnly;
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

		// ---- 1) ids: 41 unique definitions (23 Stage 5 + 9 Stage 5.2 + pilot_seat Stage 5.4 + 6 vehicle Stage 5.6 + 2 glass Stage 5.8), Find() resolves each + rejects unknown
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
			// Stage 5.8 ends at 44; Stage 6.0 adds 3 plates + 2 doors + garage_door + glass_window + 3 mech blocks = 54 definitions.
			Report(List.Num() == 54 && Unique == 54 && FindOk == 54 && bUnknown,
				FString::Printf(TEXT("blocks: 54 unique block definitions (23 Stage 5 + 9 Stage 5.2 + pilot_seat Stage 5.4 + 6 vehicle Stage 5.6 + 2 glass + 2 light blocks + hydro_generator Stage 5.8 + 3 plates + 2 doors + garage_door + glass_window + 3 mech blocks Stage 6.0) resolve via Find() and unknown ids return nullptr (%d defs, %d unique, %d resolved)"), List.Num(), Unique, FindOk));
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
					const EExoBlockCategory WantCat = EExoBlockCategory::Construction;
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
				if (!D || D->Category != EExoBlockCategory::Construction || D->Family == EExoBlockFamily::Frame) { ++BadFamilies; }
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
			// Stage 5.2 costs (plan §2 table)
			Expect(TEXT("iron_sheathing"), 0, { { TEXT("steel_plate"), 2 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 2 } });
			Expect(TEXT("iron_sheathing"), 1, { { TEXT("steel_plate"), 1 }, { TEXT("fasteners"), 2 } });
			Expect(TEXT("iron_frame"), 0, { { TEXT("metal_pipe"), 2 }, { TEXT("steel_plate"), 1 }, { TEXT("fasteners"), 2 } });
			Expect(TEXT("iron_frame"), 1, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("pipe_corner"), 0, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("pipe_corner"), 1, { { TEXT("metal_pipe"), 1 } });
			Expect(TEXT("pipe_t"), 0, { { TEXT("metal_pipe"), 2 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("pipe_t"), 1, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("pipe_x"), 0, { { TEXT("metal_pipe"), 2 }, { TEXT("fasteners"), 2 } });
			Expect(TEXT("pipe_x"), 1, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("pipe_corner_t"), 0, { { TEXT("metal_pipe"), 2 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("pipe_corner_t"), 1, { { TEXT("metal_pipe"), 1 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("wind_turbine_small"), 0, { { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("metal_grid"), 2 }, { TEXT("wire"), 1 }, { TEXT("fasteners"), 2 } });
			Expect(TEXT("wind_turbine_small"), 1, { { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("assembler_advanced"), 0, { { TEXT("steel_plate"), 3 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 }, { TEXT("servo_drive"), 1 }, { TEXT("metal_grid"), 2 }, { TEXT("energy_cell"), 1 } });
			Expect(TEXT("assembler_advanced"), 1, { { TEXT("steel_plate"), 3 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 }, { TEXT("servo_drive"), 1 }, { TEXT("metal_grid"), 1 } });
			Expect(TEXT("base_panel"), 0, { { TEXT("circuit"), 2 }, { TEXT("steel_plate"), 2 }, { TEXT("metal_grid"), 1 }, { TEXT("wire"), 2 } });
			Expect(TEXT("base_panel"), 1, { { TEXT("circuit"), 1 }, { TEXT("steel_plate"), 1 }, { TEXT("metal_grid"), 1 }, { TEXT("wire"), 1 } });
			Expect(TEXT("pilot_seat"), 0, { { TEXT("steel_plate"), 2 }, { TEXT("circuit"), 1 }, { TEXT("motor"), 1 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 2 } });
			Expect(TEXT("pilot_seat"), 1, { { TEXT("steel_plate"), 1 }, { TEXT("circuit"), 1 }, { TEXT("motor"), 1 }, { TEXT("fasteners"), 1 } });
			// Stage 5.6 vehicle parts (wheels + tracks): Big grid costs > Small grid costs
			Expect(TEXT("wheel_1x1"), 0, { { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("gear"), 2 }, { TEXT("fasteners"), 4 } });
			Expect(TEXT("wheel_1x1"), 1, { { TEXT("steel_plate"), 1 }, { TEXT("motor"), 1 }, { TEXT("gear"), 1 }, { TEXT("fasteners"), 1 } });
			Expect(TEXT("wheel_3x3"), 0, { { TEXT("steel_plate"), 6 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 4 }, { TEXT("fasteners"), 8 } });
			Expect(TEXT("wheel_3x3"), 1, { { TEXT("steel_plate"), 2 }, { TEXT("motor"), 1 }, { TEXT("gear"), 1 }, { TEXT("fasteners"), 2 } });
			Expect(TEXT("wheel_5x5"), 0, { { TEXT("steel_plate"), 14 }, { TEXT("motor"), 4 }, { TEXT("servo_drive"), 2 }, { TEXT("gear"), 8 }, { TEXT("fasteners"), 16 }, { TEXT("metal_grid"), 2 } });
			Expect(TEXT("wheel_5x5"), 1, { { TEXT("steel_plate"), 4 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 2 }, { TEXT("fasteners"), 4 }, { TEXT("metal_grid"), 1 } });
			Expect(TEXT("track_1x5"), 0, { { TEXT("steel_plate"), 8 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 4 }, { TEXT("fasteners"), 8 }, { TEXT("metal_pipe"), 2 } });
			Expect(TEXT("track_1x5"), 1, { { TEXT("steel_plate"), 3 }, { TEXT("motor"), 1 }, { TEXT("gear"), 1 }, { TEXT("fasteners"), 2 }, { TEXT("metal_pipe"), 1 } });
			Expect(TEXT("track_2x9"), 0, { { TEXT("steel_plate"), 13 }, { TEXT("motor"), 3 }, { TEXT("servo_drive"), 2 }, { TEXT("gear"), 6 }, { TEXT("fasteners"), 12 }, { TEXT("metal_pipe"), 4 }, { TEXT("metal_grid"), 2 } });
			Expect(TEXT("track_2x9"), 1, { { TEXT("steel_plate"), 4 }, { TEXT("motor"), 1 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 2 }, { TEXT("fasteners"), 4 }, { TEXT("metal_pipe"), 1 } });
			Expect(TEXT("track_3x16"), 0, { { TEXT("steel_plate"), 20 }, { TEXT("motor"), 6 }, { TEXT("servo_drive"), 4 }, { TEXT("gear"), 10 }, { TEXT("fasteners"), 20 }, { TEXT("metal_pipe"), 6 }, { TEXT("metal_grid"), 4 }, { TEXT("energy_cell"), 1 } });
			Expect(TEXT("track_3x16"), 1, { { TEXT("steel_plate"), 6 }, { TEXT("motor"), 2 }, { TEXT("servo_drive"), 1 }, { TEXT("gear"), 3 }, { TEXT("fasteners"), 6 }, { TEXT("metal_pipe"), 2 }, { TEXT("metal_grid"), 1 } });
			// Stage 5.8 glass blocks: glass item only (block 2 big / 1 small, wall 1 / 1)
			Expect(TEXT("glass_block"), 0, { { TEXT("glass"), 2 } });
			Expect(TEXT("glass_block"), 1, { { TEXT("glass"), 1 } });
			Expect(TEXT("glass_wall"), 0, { { TEXT("glass"), 1 } });
			Expect(TEXT("glass_wall"), 1, { { TEXT("glass"), 1 } });
			// Stage 5.8 hydro generator: big grid only (no small-grid cost table)
			Expect(TEXT("hydro_generator"), 0, { { TEXT("steel_plate"), 6 }, { TEXT("motor"), 2 }, { TEXT("metal_grid"), 4 }, { TEXT("wire"), 4 }, { TEXT("circuit"), 2 }, { TEXT("fasteners"), 8 } });
			// every ingredient of every def (every allowed grid) resolves to an item, counts positive, TotalCostUnits matches the sum
			for (const FExoBlockDef& D : List)
			{
				for (int32 Grid = 0; Grid < 2; ++Grid)
				{
					if (!IsAllowedOnGrid(D, Grid))
					{
						continue; // big-grid-only defs have no Small-grid cost table
					}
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

		// ---- 4) role categories (Stage 5.3: Construction/Storage/Production/Energy/Control) + functional flags/params exact
		{
			auto CategoryForFamily = [](EExoBlockFamily F) -> EExoBlockCategory
			{
				switch (F)
				{
				case EExoBlockFamily::Block: case EExoBlockFamily::Wall: case EExoBlockFamily::Floor:
				case EExoBlockFamily::Ceiling: case EExoBlockFamily::Corner: case EExoBlockFamily::Stairs:
				case EExoBlockFamily::Slope: case EExoBlockFamily::Frame:
					return EExoBlockCategory::Construction;
				case EExoBlockFamily::Pipe: case EExoBlockFamily::Container:
					return EExoBlockCategory::Storage;
				case EExoBlockFamily::Refiner: case EExoBlockFamily::Assembler: case EExoBlockFamily::AssemblerAdvanced:
					return EExoBlockCategory::Production;
				case EExoBlockFamily::Battery: case EExoBlockFamily::Solar: case EExoBlockFamily::WindTurbine:
				case EExoBlockFamily::Light: case EExoBlockFamily::HydroTurbine:
					return EExoBlockCategory::Energy;
				case EExoBlockFamily::BasePanel: case EExoBlockFamily::PilotSeat:
				case EExoBlockFamily::Rotor: case EExoBlockFamily::Piston: case EExoBlockFamily::Hinge:
					return EExoBlockCategory::Control;
				case EExoBlockFamily::Wheel: case EExoBlockFamily::Track:
					return EExoBlockCategory::Movement;
				case EExoBlockFamily::Glass:
				case EExoBlockFamily::Plate: case EExoBlockFamily::Door: case EExoBlockFamily::GarageDoor: case EExoBlockFamily::Window:
					return EExoBlockCategory::Construction;
				default:
					return EExoBlockCategory::Construction;
				}
			};
			struct FExpect
			{
				const TCHAR* Id; EExoBlockFamily Family; FIntVector Big; FIntVector Small;
				bool bStoresItems; bool bIsPipe; bool bGen; bool bCon; bool bStoreP;
				float PeakW; float UseW; float CapWh; float MaxChg; float MaxDis;
				int32 InSlots; int32 OutSlots; bool bHasPorts;
			};
			const FExpect Exp[] = {
				{ TEXT("conveyor"), EExoBlockFamily::Pipe, FIntVector(1, 1, 1), FIntVector(1, 1, 1), false, true, false, false, false, 0, 0, 0, 0, 0, 0, 0, true },
				{ TEXT("container"), EExoBlockFamily::Container, FIntVector(1, 1, 1), FIntVector(4, 4, 4), true, false, false, false, false, 0, 0, 0, 0, 0, 27, 0, false },
				{ TEXT("battery_large"), EExoBlockFamily::Battery, FIntVector(1, 1, 1), FIntVector(4, 4, 4), false, false, false, false, true, 0, 0, 2000, 500, 500, 0, 0, false },
				{ TEXT("battery_small"), EExoBlockFamily::Battery, FIntVector(1, 1, 1), FIntVector(1, 1, 2), false, false, false, false, true, 0, 0, 250, 80, 80, 0, 0, false },
				{ TEXT("solar_panel"), EExoBlockFamily::Solar, FIntVector(2, 1, 1), FIntVector(8, 4, 1), false, false, true, false, false, 500, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("refiner"), EExoBlockFamily::Refiner, FIntVector(2, 1, 1), FIntVector(8, 4, 4), true, false, false, true, false, 0, 40, 0, 0, 0, 6, 4, true },
				{ TEXT("assembler"), EExoBlockFamily::Assembler, FIntVector(2, 1, 1), FIntVector(8, 4, 4), true, false, false, true, false, 0, 60, 0, 0, 0, 8, 4, true },
				{ TEXT("wind_turbine_small"), EExoBlockFamily::WindTurbine, FIntVector(1, 1, 2), FIntVector(4, 4, 8), false, false, true, false, false, 450, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("assembler_advanced"), EExoBlockFamily::AssemblerAdvanced, FIntVector(2, 1, 1), FIntVector(8, 4, 4), true, false, false, true, false, 0, 120, 0, 0, 0, 12, 6, true },
				{ TEXT("base_panel"), EExoBlockFamily::BasePanel, FIntVector(1, 1, 1), FIntVector(4, 4, 4), false, false, false, false, false, 0, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("pilot_seat"), EExoBlockFamily::PilotSeat, FIntVector(1, 1, 1), FIntVector(4, 4, 4), false, false, false, false, false, 0, 0, 0, 0, 0, 0, 0, false },
				// Stage 5.6 vehicle parts: consume power under load (bConsumesPower true, PowerUseW 0 = draw comes from simulation), no storage/ports
				{ TEXT("wheel_1x1"), EExoBlockFamily::Wheel, FIntVector(1, 1, 1), FIntVector(4, 4, 4), false, false, false, true, false, 0, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("wheel_3x3"), EExoBlockFamily::Wheel, FIntVector(3, 3, 3), FIntVector(12, 12, 12), false, false, false, true, false, 0, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("wheel_5x5"), EExoBlockFamily::Wheel, FIntVector(5, 5, 5), FIntVector(20, 20, 20), false, false, false, true, false, 0, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("track_1x5"), EExoBlockFamily::Track, FIntVector(5, 1, 1), FIntVector(20, 4, 4), false, false, false, true, false, 0, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("track_2x9"), EExoBlockFamily::Track, FIntVector(9, 2, 1), FIntVector(36, 8, 4), false, false, false, true, false, 0, 0, 0, 0, 0, 0, 0, false },
				{ TEXT("track_3x16"), EExoBlockFamily::Track, FIntVector(16, 3, 1), FIntVector(64, 12, 4), false, false, false, true, false, 0, 0, 0, 0, 0, 0, 0, false },
				// Stage 5.8 light blocks: mains-powered consumers (60 W lamp / 400 W spotlight), no generation/storage/items/ports
				{ TEXT("lamp"), EExoBlockFamily::Light, FIntVector(1, 1, 1), FIntVector(4, 4, 4), false, false, false, true, false, 0, 60, 0, 0, 0, 0, 0, false },
				{ TEXT("spotlight"), EExoBlockFamily::Light, FIntVector(1, 1, 1), FIntVector(4, 4, 4), false, false, false, true, false, 0, 400, 0, 0, 0, 0, 0, false },
				// Stage 5.8 hydro generator: big-grid-only 5x3x3 m water turbine, 3000 W peak, generates power, no storage/ports
				{ TEXT("hydro_generator"), EExoBlockFamily::HydroTurbine, FIntVector(5, 3, 3), FIntVector(1, 1, 1), false, false, true, false, false, 3000, 0, 0, 0, 0, 0, 0, false },
			};
			int32 BadFunc = 0;
			int32 FunctionalCount = 0;
			int32 CatCounts[6] = { 0, 0, 0, 0, 0, 0 };
			for (const FExoBlockDef& D : List)
			{
				const EExoBlockCategory WantCat = CategoryForFamily(D.Family);
				if (D.Category != WantCat)
				{
					++BadFunc;
				}
				const int32 CatIdx = static_cast<int32>(D.Category);
				if (CatIdx >= 0 && CatIdx <= static_cast<int32>(EExoBlockCategory::Movement))
				{
					++CatCounts[CatIdx];
				}
				else
				{
					++BadFunc;
				}
				if (D.Category == EExoBlockCategory::Construction)
				{
					// construction blocks (wood/stone families + iron_sheathing/iron_frame): non-functional, no ports/power/storage
					if (D.bFunctional || !D.bConductive || D.bStoresItems || D.bIsPipe || D.bGeneratesPower || D.bConsumesPower || D.bStoresPower
						|| D.PowerPeakW != 0.0f || D.PowerUseW != 0.0f || D.PowerCapWh != 0.0f || D.MaxChargeW != 0.0f || D.MaxDischargeW != 0.0f
						|| D.InputSlots != 0 || D.OutputSlots != 0 || D.Ports.Num() != 0)
					{
						++BadFunc;
					}
				}
				else
				{
					++FunctionalCount;
					if (!D.bFunctional || !D.bConductive)
					{
						++BadFunc;
					}
					if (D.Category == EExoBlockCategory::Storage && D.Family == EExoBlockFamily::Pipe)
					{
						if (!D.bIsPipe || D.bStoresItems || D.bGeneratesPower || D.bConsumesPower || D.bStoresPower
							|| D.PowerPeakW != 0.0f || D.PowerUseW != 0.0f || D.PowerCapWh != 0.0f || D.MaxChargeW != 0.0f || D.MaxDischargeW != 0.0f
							|| D.InputSlots != 0 || D.OutputSlots != 0 || D.Ports.Num() == 0 || D.DefaultFilter != EExoItemFilter::All)
						{
							++BadFunc;
						}
					}
					else if (D.Category == EExoBlockCategory::Production)
					{
						if (!D.bStoresItems || !D.bConsumesPower || D.bIsPipe || D.bGeneratesPower || D.bStoresPower || D.PowerUseW <= 0.0f)
						{
							++BadFunc;
						}
					}
					else if (D.Category == EExoBlockCategory::Energy)
					{
						if (D.Family == EExoBlockFamily::Light)
						{
							// Stage 5.8 lights: consume power (rated W), never generate/store energy, no storage/ports.
							if (!D.bConsumesPower || D.bGeneratesPower || D.bStoresPower || D.bStoresItems || D.bIsPipe
								|| D.PowerUseW <= 0.0f || D.PowerPeakW != 0.0f || D.PowerCapWh != 0.0f
								|| D.InputSlots != 0 || D.OutputSlots != 0 || D.Ports.Num() != 0)
							{
								++BadFunc;
							}
						}
						else if (D.bConsumesPower || D.bStoresItems || D.bIsPipe || (!D.bGeneratesPower && !D.bStoresPower))
						{
							++BadFunc;
						}
					}
					else if (D.Category == EExoBlockCategory::Control)
					{
						if (D.bConsumesPower || D.bGeneratesPower || D.bStoresPower || D.bStoresItems || D.bIsPipe
							|| D.PowerPeakW != 0.0f || D.PowerUseW != 0.0f || D.InputSlots != 0 || D.OutputSlots != 0 || D.Ports.Num() != 0)
						{
							++BadFunc;
						}
					}
					else if (D.Category == EExoBlockCategory::Movement)
					{
						// vehicle parts: consume power under load (PowerUseW 0, draw from simulation), no generation/storage/items/ports
						if (!D.bConsumesPower || D.bGeneratesPower || D.bStoresPower || D.bStoresItems || D.bIsPipe
							|| D.PowerPeakW != 0.0f || D.PowerUseW != 0.0f || D.PowerCapWh != 0.0f || D.MaxChargeW != 0.0f || D.MaxDischargeW != 0.0f
							|| D.InputSlots != 0 || D.OutputSlots != 0 || D.Ports.Num() != 0 || D.DefaultFilter != EExoItemFilter::All
							|| D.VehiclePart == EExoVehiclePart::None || D.VehicleMountMeshPath.IsEmpty() || D.VehicleSizeBlocks < 1 || D.VehicleWidthBlocks < 1)
						{
							++BadFunc;
						}
					}
				}
			}
			for (const FExpect& E : Exp)
			{
				const FExoBlockDef* D = Find(FName(E.Id));
				if (!D || D->Category != CategoryForFamily(E.Family) || D->Family != E.Family
					|| D->SizeCellsBig != E.Big || D->SizeCellsSmall != E.Small
					|| D->bFunctional != true || !D->bConductive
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
			Report(FunctionalCount == 27 && BadFunc == 0 && bContainerFilterDefault
				&& CatCounts[0] == 27 && CatCounts[1] == 6 && CatCounts[2] == 3 && CatCounts[3] == 7 && CatCounts[4] == 5 && CatCounts[5] == 6,
				FString::Printf(TEXT("blocks: role categories cover all 54 defs (Construction %d = 16 wood/stone + iron block/frame + 2 glass + 3 plates + 2 doors + garage_door + glass_window; Storage %d = container/conveyor/4 pipes; Production %d = refiner/assembler/advanced; Energy %d = solar/batteries/wind + hydro generator + lamp/spotlight lights; Control %d = base panel + pilot seat + 3 mech blocks; Movement %d = 3 wheels + 3 tracks) and 27 functional defs match the contract table (sizes, flags, solar 500 W, wind 450 W, hydro 3000 W, batteries 2000/500/500 + 250/80/80, machines 40/60/120 W, lights 60/400 W consume power no storage/ports, slots 27/0, 6/4, 8/4, 12/6, vehicle parts consume power 0 W no storage/ports; %d bad)"),
					CatCounts[0], CatCounts[1], CatCounts[2], CatCounts[3], CatCounts[4], CatCounts[5], BadFunc));
		}

		// ---- 5) explicit ports: machines (refiner/assembler/assembler_advanced), pipes (±X conveyor + 4 curved) and defaults
		{
			int32 BadPorts = 0;
			for (const TCHAR* Id : { TEXT("refiner"), TEXT("assembler"), TEXT("assembler_advanced") })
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
					(void)bAnyGrid; // interior feed ports (advanced assembler x=1 -X on Big) are harmless; boundary presence checked per grid below
					if (!bFlagOk)
					{
						++Bad;
					}
				}
				for (int32 Grid = 0; Grid < 2; ++Grid)
				{
					const FIntVector Size = SizeCellsFor(*D, Grid);
					int32 InCells = 0;
					bool bHasOut = false;
					for (const FExoPortDef& P : D->Ports)
					{
						if (!FaceIsValid(P, Size))
						{
							continue;
						}
						if (P.Dir == FIntVector(-1, 0, 0) && P.bInput && !P.bOutput)
						{
							++InCells;
						}
						if (P.Dir == FIntVector(1, 0, 0) && P.bOutput && !P.bInput)
						{
							bHasOut = true;
						}
					}
					if (InCells == 0 || !bHasOut)
					{
						++Bad;
					}
					if (FString(Id) == TEXT("assembler_advanced"))
					{
						// Contract: input -X at cells x=0 and x=1 (defined), output +X at x=1 (Big 2x1x1) / x=7 (Small 8x4x4).
						bool bIn0 = false, bIn1 = false, bOutBig = false, bOutSmall = false;
						for (const FExoPortDef& P : D->Ports)
						{
							if (P.Dir == FIntVector(-1, 0, 0) && P.bInput && !P.bOutput && P.CellOffset == FIntVector(0, 0, 0)) bIn0 = true;
							if (P.Dir == FIntVector(-1, 0, 0) && P.bInput && !P.bOutput && P.CellOffset == FIntVector(1, 0, 0)) bIn1 = true;
							if (P.Dir == FIntVector(1, 0, 0) && P.bOutput && !P.bInput && P.CellOffset == FIntVector(1, 0, 0)) bOutBig = true;
							if (P.Dir == FIntVector(1, 0, 0) && P.bOutput && !P.bInput && P.CellOffset == FIntVector(7, 0, 0)) bOutSmall = true;
						}
						if (!bIn0 || !bIn1 || !bOutBig || !bOutSmall)
						{
							++Bad;
						}
					}
				}
				if (Bad != 0)
				{
					++BadPorts;
				}
			}
			// Pipe defs: exact bidirectional port direction sets.
			struct FPipeSpec { const TCHAR* Id; std::initializer_list<FIntVector> Dirs; };
			const FIntVector PX(1, 0, 0), MX(-1, 0, 0), PY(0, 1, 0), MY(0, -1, 0), PZ(0, 0, 1);
			const FPipeSpec PipeSpecs[] = {
				{ TEXT("conveyor"), { PX, MX } },
				{ TEXT("pipe_corner"), { PX, PY } },
				{ TEXT("pipe_t"), { MX, PX, PY } },
				{ TEXT("pipe_x"), { MX, PX, MY, PY } },
				{ TEXT("pipe_corner_t"), { PX, PY, PZ } },
			};
			int32 BadPipes = 0;
			for (const FPipeSpec& S : PipeSpecs)
			{
				const FExoBlockDef* D = Find(FName(S.Id));
				if (!D || D->Ports.Num() != static_cast<int32>(S.Dirs.size()) || D->SizeCellsBig != FIntVector(1, 1, 1) || D->SizeCellsSmall != FIntVector(1, 1, 1))
				{
					++BadPipes;
					continue;
				}
				for (const FIntVector& Dir : S.Dirs)
				{
					bool bFound = false;
					for (const FExoPortDef& P : D->Ports)
					{
						if (P.Dir == Dir && P.CellOffset == FIntVector(0, 0, 0) && P.bInput && P.bOutput && P.Filter == EExoItemFilter::All)
						{
							bFound = true;
						}
					}
					if (!bFound) ++BadPipes;
				}
				for (const FExoPortDef& P : D->Ports)
				{
					bool bListed = false;
					for (const FIntVector& Dir : S.Dirs) { if (P.Dir == Dir) bListed = true; }
					if (!bListed || !P.bInput || !P.bOutput) ++BadPipes;
				}
			}
			int32 DefaultPortDefs = 0;
			for (const TCHAR* Id : { TEXT("container"), TEXT("battery_large"), TEXT("battery_small"), TEXT("solar_panel") })
			{
				const FExoBlockDef* D = Find(FName(Id));
				if (D && D->Ports.Num() == 0)
				{
					++DefaultPortDefs;
				}
			}
			Report(BadPorts == 0 && BadPipes == 0 && DefaultPortDefs == 4,
				FString::Printf(TEXT("blocks: explicit ports — machines input -X / output +X (refiner/assembler; advanced 2 input cells on Big); conveyor ±X + curved pipes corner(+X,+Y) T(-X,+X,+Y) X(4-way) corner-T(+X,+Y,+Z) bidirectional; containers/batteries/solar default all-face (%d bad machines, %d bad pipes, %d default)"), BadPorts, BadPipes, DefaultPortDefs));
		}

		// ---- 5b) Stage 5.2 wind turbine rotor fields + base panel flags
		{
			const FExoBlockDef* Turbine = Find(FName(TEXT("wind_turbine_small")));
			const FString WantRotor = TEXT("/Game/Construction/Meshes/SM_Con_wind_turbine_rotor.SM_Con_wind_turbine_rotor");
			const bool bRotor = Turbine && Turbine->Family == EExoBlockFamily::WindTurbine && Turbine->PowerPeakW == 450.0f
				&& Turbine->RotorMeshPath == WantRotor
				&& Turbine->RotorOffsetCm.Equals(FVector(85.0, 50.0, 185.0), 0.001)
				&& Turbine->RotorAxis.Equals(FVector(1.0, 0.0, 0.0), 0.001)
				&& FMath::IsNearlyEqual(Turbine->RotorMaxRadPerSec, 9.0f, 0.001f)
				&& Turbine->bGeneratesPower && !Turbine->bConsumesPower && !Turbine->bStoresItems
				&& Turbine->SizeCellsBig == FIntVector(1, 1, 2) && Turbine->SizeCellsSmall == FIntVector(4, 4, 8)
				&& Turbine->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_wind_turbine.SM_Con_wind_turbine");
			const FExoBlockDef* Panel = Find(FName(TEXT("base_panel")));
			const bool bPanel = Panel && Panel->Family == EExoBlockFamily::BasePanel && Panel->Category == EExoBlockCategory::Control
				&& Panel->bFunctional && Panel->bConductive && !Panel->bStoresItems && Panel->PowerUseW == 0.0f
				&& Panel->SizeCellsBig == FIntVector(1, 1, 1) && Panel->SizeCellsSmall == FIntVector(4, 4, 4)
				&& Panel->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_base_panel.SM_Con_base_panel");
			const FExoBlockDef* Sheath = Find(FName(TEXT("iron_sheathing")));
			const FExoBlockDef* Frame = Find(FName(TEXT("iron_frame")));
			const bool bIronConstruction = Sheath && Frame && Sheath->Category == EExoBlockCategory::Construction && Frame->Category == EExoBlockCategory::Construction
				&& Sheath->Family == EExoBlockFamily::Block && Frame->Family == EExoBlockFamily::Frame
				&& !Sheath->bFunctional && !Frame->bFunctional && Sheath->bConductive && Frame->bConductive
				&& Sheath->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_iron_sheathing.SM_Con_iron_sheathing")
				&& Frame->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_iron_frame.SM_Con_iron_frame");
			Report(bRotor && bPanel && bIronConstruction,
				FString::Printf(TEXT("blocks: wind_turbine_small rotor (SM_Con_wind_turbine_rotor, offset 85/50/185, axis +X, max 9 rad/s, 450 W, 1x1x2 / 4x4x8, Energy), base_panel (BasePanel, Control, 1x1x1 / 4x4x4, no storage, 0 W) and iron construction blocks (Block/Frame family, Construction category, mesh contracts)")));
		}

		// ---- 5c) Stage 5.4: physical mass/buoyancy for all 43 blocks + pilot_seat definition
		{
			int32 BadPhysical = 0;
			for (const FExoBlockDef& D : List)
			{
				if (!(D.MassKg > 0.0f) || !(D.BuoyancyVolumeCm3 > 0.0f))
				{
					++BadPhysical;
				}
			}
			const FExoBlockDef* WoodBlock = Find(FName(TEXT("wood_block")));
			const FExoBlockDef* StoneBlock = Find(FName(TEXT("stone_block")));
			const bool bWoodFloats = WoodBlock && (WoodBlock->MassKg * 1000.0f < WoodBlock->BuoyancyVolumeCm3);
			const bool bStoneSinks = StoneBlock && (StoneBlock->MassKg * 1000.0f > StoneBlock->BuoyancyVolumeCm3);
			const FExoBlockDef* Seat = Find(FName(TEXT("pilot_seat")));
			const bool bSeat = Seat && Seat->Family == EExoBlockFamily::PilotSeat && Seat->Category == EExoBlockCategory::Control
				&& Seat->NameRu == TEXT("Кресло пилота") && Seat->NameEn == TEXT("Pilot Seat")
				&& Seat->DescRu.Contains(TEXT("[F]")) && Seat->DescEn.Contains(TEXT("[F]"))
				&& Seat->SizeCellsBig == FIntVector(1, 1, 1) && Seat->SizeCellsSmall == FIntVector(4, 4, 4)
				&& Seat->bFunctional && Seat->bConductive && !Seat->bStoresItems && !Seat->bIsPipe && !Seat->bGeneratesPower && !Seat->bConsumesPower && !Seat->bStoresPower
				&& Seat->PowerUseW == 0.0f && Seat->PowerPeakW == 0.0f && Seat->InputSlots == 0 && Seat->OutputSlots == 0 && Seat->Ports.Num() == 0
				&& Seat->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_pilot_seat.SM_Con_pilot_seat")
				&& Seat->IconId == FName(TEXT("block_pilot_seat"))
				&& FMath::IsNearlyEqual(Seat->MassKg, 85.0f, 0.01f) && FMath::IsNearlyEqual(Seat->BuoyancyVolumeCm3, 1000000.0f, 1.0f)
				&& CostEquals(Seat->CostBig, { { TEXT("steel_plate"), 2 }, { TEXT("circuit"), 1 }, { TEXT("motor"), 1 }, { TEXT("metal_grid"), 1 }, { TEXT("fasteners"), 2 } })
				&& CostEquals(Seat->CostSmall, { { TEXT("steel_plate"), 1 }, { TEXT("circuit"), 1 }, { TEXT("motor"), 1 }, { TEXT("fasteners"), 1 } });
			Report(BadPhysical == 0 && bWoodFloats && bStoneSinks,
				FString::Printf(TEXT("blocks: all 54 defs have MassKg > 0 and BuoyancyVolumeCm3 > 0 (%d bad); wood_block %.0f kg / %.0f cm3 floats, stone_block %.0f kg / %.0f cm3 sinks"),
					BadPhysical, WoodBlock ? WoodBlock->MassKg : 0.0f, WoodBlock ? WoodBlock->BuoyancyVolumeCm3 : 0.0f, StoneBlock ? StoneBlock->MassKg : 0.0f, StoneBlock ? StoneBlock->BuoyancyVolumeCm3 : 0.0f));
			Report(bSeat, TEXT("blocks: pilot_seat — PilotSeat / Control, 1x1x1 / 4x4x4, functional conductive 0 W no storage/ports, mesh SM_Con_pilot_seat, icon block_pilot_seat, costs steel_plate+circuit+motor+metal_grid+fasteners, 85 kg / 1,000,000 cm3"));
		}

		// ---- 5d) Stage 5.6: vehicle parts (wheels + caterpillar tracks) — ids, family/category, sizes, part data, meshes, mass, costs
		{
			struct FVehExpect
			{
				const TCHAR* Id; const TCHAR* RuName; const TCHAR* EnName;
				EExoBlockFamily Family; EExoVehiclePart Part;
				FIntVector Big; FIntVector Small; int32 SizeBlocks; int32 WidthBlocks;
				const TCHAR* Mesh; const TCHAR* MountMesh; const TCHAR* Icon;
				float MassKg; float BuoyancyCm3;
			};
			const FVehExpect Veh[] = {
				{ TEXT("wheel_1x1"), TEXT("Колесо 1×1"), TEXT("Wheel 1×1"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, FIntVector(1, 1, 1), FIntVector(4, 4, 4), 1, 1, TEXT("SM_Con_wheel_1"), TEXT("SM_Con_wheelsusp_1"), TEXT("block_wheel_1x1"), 60.0f, 1000000.0f },
				{ TEXT("wheel_3x3"), TEXT("Колесо 3×3"), TEXT("Wheel 3×3"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, FIntVector(3, 3, 3), FIntVector(12, 12, 12), 3, 1, TEXT("SM_Con_wheel_3"), TEXT("SM_Con_wheelsusp_3"), TEXT("block_wheel_3x3"), 480.0f, 27000000.0f },
				{ TEXT("wheel_5x5"), TEXT("Колесо 5×5"), TEXT("Wheel 5×5"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, FIntVector(5, 5, 5), FIntVector(20, 20, 20), 5, 1, TEXT("SM_Con_wheel_5"), TEXT("SM_Con_wheelsusp_5"), TEXT("block_wheel_5x5"), 1400.0f, 125000000.0f },
				{ TEXT("track_1x5"), TEXT("Гусеница 1×5"), TEXT("Track 1×5"), EExoBlockFamily::Track, EExoVehiclePart::Track, FIntVector(5, 1, 1), FIntVector(20, 4, 4), 5, 1, TEXT("SM_Con_track_1x5"), TEXT("SM_Con_trackframe_1x5"), TEXT("block_track_1x5"), 520.0f, 5000000.0f },
				{ TEXT("track_2x9"), TEXT("Гусеница 2×9"), TEXT("Track 2×9"), EExoBlockFamily::Track, EExoVehiclePart::Track, FIntVector(9, 2, 1), FIntVector(36, 8, 4), 9, 2, TEXT("SM_Con_track_2x9"), TEXT("SM_Con_trackframe_2x9"), TEXT("block_track_2x9"), 1900.0f, 18000000.0f },
				{ TEXT("track_3x16"), TEXT("Гусеница 3×16"), TEXT("Track 3×16"), EExoBlockFamily::Track, EExoVehiclePart::Track, FIntVector(16, 3, 1), FIntVector(64, 12, 4), 16, 3, TEXT("SM_Con_track_3x16"), TEXT("SM_Con_trackframe_3x16"), TEXT("block_track_3x16"), 5200.0f, 48000000.0f },
			};
			int32 BadVeh = 0;
			int32 PartCounts[3] = { 0, 0, 0 }; // None / Wheel / Track
			for (const FExoBlockDef& D : List)
			{
				const int32 PartIdx = static_cast<int32>(D.VehiclePart);
				if (PartIdx >= 0 && PartIdx <= 2) { ++PartCounts[PartIdx]; } else { ++BadVeh; }
			}
			FString VehFailInfo;
			for (const FVehExpect& E : Veh)
			{
				const FExoBlockDef* D = Find(FName(E.Id));
				const FString WantMesh = FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), E.Mesh, E.Mesh);
				const FString WantMount = FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), E.MountMesh, E.MountMesh);
				const FString WantDescRu = (E.Part == EExoVehiclePart::Wheel) ? FString(TEXT("Колесо")) : FString(TEXT("Гусеничный движитель"));
				int32 Mask = 0;
				if (!D)
				{
					Mask = 0xFFFF;
				}
				else
				{
					if (!(D->Category == EExoBlockCategory::Movement && D->Family == E.Family && D->VehiclePart == E.Part)) { Mask |= 1; }
					if (!(D->NameRu == E.RuName && D->NameEn == E.EnName)) { Mask |= 2; }
					if (!(D->DescRu.Contains(WantDescRu) && D->DescRu.Contains(TEXT("верхней монтажной гранью")) && D->DescRu.Contains(TEXT("из кресла пилота")) && D->DescRu.Contains(TEXT("в панели пилота")) && D->DescRu.Contains(TEXT("Потребляет энергию под нагрузкой")))) { Mask |= 4; }
					if (!(D->DescEn.Contains(TEXT("top mounting face")) && D->DescEn.Contains(TEXT("Pilot Seat")) && D->DescEn.Contains(TEXT("pilot panel")) && D->DescEn.Contains(TEXT("Consumes power under load")))) { Mask |= 8; }
					if (!(D->SizeCellsBig == E.Big && D->SizeCellsSmall == E.Small)) { Mask |= 16; }
					if (!(D->VehicleSizeBlocks == E.SizeBlocks && D->VehicleWidthBlocks == E.WidthBlocks && D->MeshCompletePath == WantMesh && D->VehicleMountMeshPath == WantMount && D->IconId == FName(E.Icon))) { Mask |= 32; }
					if (!(FMath::IsNearlyEqual(D->MassKg, E.MassKg, 0.01f) && FMath::IsNearlyEqual(D->BuoyancyVolumeCm3, E.BuoyancyCm3, 1.0f))) { Mask |= 64; }
					if (!(D->bFunctional && D->bConductive && D->bConsumesPower && !D->bGeneratesPower && !D->bStoresPower && !D->bStoresItems && !D->bIsPipe
						&& D->PowerUseW == 0.0f && D->PowerPeakW == 0.0f && D->PowerCapWh == 0.0f && D->MaxChargeW == 0.0f && D->MaxDischargeW == 0.0f
						&& D->InputSlots == 0 && D->OutputSlots == 0 && D->Ports.Num() == 0)) { Mask |= 128; }
					if (!(D->CostBig.Num() > 0 && D->CostSmall.Num() > 0 && TotalCostUnits(D->CostBig) > TotalCostUnits(D->CostSmall))) { Mask |= 256; }
					// physical size consistency: Small cells = Big cells x 4; track length X / width Y; wheel width = 1
					if (D->SizeCellsSmall != D->SizeCellsBig * 4) { Mask |= 512; }
					if (E.Part == EExoVehiclePart::Wheel && (D->SizeCellsBig.X != E.SizeBlocks || D->SizeCellsBig.Y != E.SizeBlocks || D->SizeCellsBig.Z != E.SizeBlocks || E.WidthBlocks != 1)) { Mask |= 1024; }
					if (E.Part == EExoVehiclePart::Track && (D->SizeCellsBig.X != E.SizeBlocks || D->SizeCellsBig.Y != E.WidthBlocks || D->SizeCellsBig.Z != 1)) { Mask |= 2048; }
				}
				if (Mask != 0)
				{
					++BadVeh;
					VehFailInfo += FString::Printf(TEXT(" %s:0x%x"), E.Id, Mask);
				}
			}
			const bool bThreeFamilies = PartCounts[1] == 3 && PartCounts[2] == 3 && PartCounts[0] == 48; // 48 non-vehicle defs (incl. 10 Stage 6.0 blocks) + 3 wheels + 3 tracks
			const bool bMovementLabel = CategoryLabel(EExoBlockCategory::Movement) == ExoLoc::Tr(TEXT("Движение"), TEXT("Movement"));
			Report(BadVeh == 0 && bThreeFamilies && bMovementLabel,
				FString::Printf(TEXT("blocks: Stage 5.6 vehicle parts — 6 defs in category Movement (RU «Движение»), Wheel x3 (wheel_1x1/3x3/5x5) + Track x3 (track_1x5/2x9/3x16), sizes Big->Small x4 cells, VehiclePart/SizeBlocks/WidthBlocks, complete + mount meshes SM_Con_wheel_*/wheelsusp_*, SM_Con_track_*/trackframe_*, icons block_*, mass/buoyancy (60..5200 kg / 1..48 M cm3), functional conductive consumers 0 W no storage/ports, costs Big > Small; EExoVehiclePart counts None %d / Wheel %d / Track %d (%d bad%s)"),
					PartCounts[0], PartCounts[1], PartCounts[2], BadVeh, *VehFailInfo));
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
				// Stage 5.2
				{ TEXT("iron_sheathing"), TEXT("block_iron") }, { TEXT("iron_frame"), TEXT("frame_iron") },
				{ TEXT("pipe_corner"), TEXT("pipe_corner") }, { TEXT("pipe_t"), TEXT("pipe_t") }, { TEXT("pipe_x"), TEXT("pipe_x") },
				{ TEXT("pipe_corner_t"), TEXT("pipe_corner_t") }, { TEXT("wind_turbine_small"), TEXT("block_turbine") },
				{ TEXT("assembler_advanced"), TEXT("block_assembler_advanced") }, { TEXT("base_panel"), TEXT("block_base_panel") },
				// Stage 5.4
				{ TEXT("pilot_seat"), TEXT("block_pilot_seat") },
				// Stage 5.6
				{ TEXT("wheel_1x1"), TEXT("block_wheel_1x1") }, { TEXT("wheel_3x3"), TEXT("block_wheel_3x3") }, { TEXT("wheel_5x5"), TEXT("block_wheel_5x5") },
				{ TEXT("track_1x5"), TEXT("block_track_1x5") }, { TEXT("track_2x9"), TEXT("block_track_2x9") }, { TEXT("track_3x16"), TEXT("block_track_3x16") },
				// Stage 5.8
				{ TEXT("glass_block"), TEXT("block_glass") }, { TEXT("glass_wall"), TEXT("wall_glass") },
				{ TEXT("lamp"), TEXT("block_lamp") }, { TEXT("spotlight"), TEXT("block_spotlight") },
				{ TEXT("hydro_generator"), TEXT("block_hydro") },
				// Stage 6.0
				{ TEXT("plate_wood"), TEXT("block_plate_wood") }, { TEXT("plate_stone"), TEXT("block_plate_stone") }, { TEXT("plate_metal"), TEXT("block_plate_metal") },
				{ TEXT("door_wood"), TEXT("block_door_wood") }, { TEXT("door_metal"), TEXT("block_door_metal") }, { TEXT("garage_door"), TEXT("block_garage_door") },
				{ TEXT("glass_window"), TEXT("block_window") },
				{ TEXT("mech_rotor"), TEXT("block_rotor") }, { TEXT("mech_piston"), TEXT("block_piston") }, { TEXT("mech_hinge"), TEXT("block_hinge") },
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
			Report(BadIcons == 0 && BadPaths == 0 && UE_ARRAY_COUNT(Icons) == 54,
				FString::Printf(TEXT("blocks: exact icon ids for all 54 blocks (incl. block_plate_* / block_door_* / block_garage_door / block_window / block_rotor / block_piston / block_hinge), FrameGhost/GreyClay material paths, complete meshes under /Game/Construction/Meshes/SM_Con_* (%d bad icons, %d bad paths)"), BadIcons, BadPaths));
		}

		// ---- 6b) Stage 5.8 glass blocks: family/category, translucent material contract (mesh-own material on complete stage),
		//          solid collision flags, no power/storage/ports, costs, mass/buoyancy, RU/EN names
		{
			struct FGlassSpec { const TCHAR* Id; const TCHAR* Ru; const TCHAR* En; const TCHAR* Mesh; const TCHAR* Icon; int32 BigCost; int32 SmallCost; float MassKg; float VolCm3; };
			const FGlassSpec Glass[] = {
				{ TEXT("glass_block"), TEXT("Стеклянный блок"), TEXT("Glass Block"), TEXT("SM_Con_glass_block"), TEXT("block_glass"), 2, 1, 1300.0f, 1000000.0f },
				{ TEXT("glass_wall"), TEXT("Стеклянная стена"), TEXT("Glass Wall"), TEXT("SM_Con_glass_wall"), TEXT("wall_glass"), 1, 1, 420.0f, 180000.0f },
			};
			int32 BadGlass = 0;
			for (const FGlassSpec& G : Glass)
			{
				const FExoBlockDef* D = Find(FName(G.Id));
				const FString WantMesh = FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), G.Mesh, G.Mesh);
				if (!D || D->Family != EExoBlockFamily::Glass || D->Category != EExoBlockCategory::Construction
					|| D->NameRu != G.Ru || D->NameEn != G.En || D->DescRu.IsEmpty() || D->DescEn.IsEmpty()
					|| D->MeshCompletePath != WantMesh || D->IconId != FName(G.Icon)
					|| D->SizeCellsBig != FIntVector(1, 1, 1) || D->SizeCellsSmall != FIntVector(1, 1, 1)
					|| D->bFunctional || !D->bConductive || D->bStoresItems || D->bIsPipe || D->bGeneratesPower || D->bConsumesPower || D->bStoresPower
					|| D->PowerUseW != 0.0f || D->InputSlots != 0 || D->OutputSlots != 0 || D->Ports.Num() != 0
					|| !CostEquals(D->CostBig, { { TEXT("glass"), G.BigCost } }) || !CostEquals(D->CostSmall, { { TEXT("glass"), G.SmallCost } })
					|| !FMath::IsNearlyEqual(D->MassKg, G.MassKg, 0.01f) || !FMath::IsNearlyEqual(D->BuoyancyVolumeCm3, G.VolCm3, 1.0f)
					|| !(D->MassKg * 1000.0f > D->BuoyancyVolumeCm3)) // glass sinks
				{
					++BadGlass;
				}
			}
			Report(BadGlass == 0, FString::Printf(TEXT("blocks: Stage 5.8 glass — glass_block (Стеклянный блок / Glass Block, 2 glass big / 1 small, 1300 kg / 1,000,000 cm3) and glass_wall (Стеклянная стена / Glass Wall, 1 glass, 420 kg / 180,000 cm3): family Glass, category Construction, 1x1x1 cells on both grids, solid non-functional conductive blocks without power/storage/ports, meshes SM_Con_glass_block / SM_Con_glass_wall (own M_Con_Glass material), icons block_glass / wall_glass, both sink (%d bad)"), BadGlass));
		}

		// ---- 6c) Stage 6.0 building blocks (plates, doors, garage door, window) + mech defs (meshes by MECH-JOINTS)
		{
			struct FNewSpec { const TCHAR* Id; EExoBlockFamily Family; EExoBlockCategory Cat; FIntVector Big; FIntVector Small; const TCHAR* Mesh; bool bBigOnly; bool bFunctional; };
			const FNewSpec NewDefs[] = {
				{ TEXT("plate_wood"), EExoBlockFamily::Plate, EExoBlockCategory::Construction, FIntVector(1, 1, 1), FIntVector(4, 4, 4), TEXT("SM_Con_plate_wood"), false, false },
				{ TEXT("plate_stone"), EExoBlockFamily::Plate, EExoBlockCategory::Construction, FIntVector(1, 1, 1), FIntVector(4, 4, 4), TEXT("SM_Con_plate_stone"), false, false },
				{ TEXT("plate_metal"), EExoBlockFamily::Plate, EExoBlockCategory::Construction, FIntVector(1, 1, 1), FIntVector(4, 4, 4), TEXT("SM_Con_plate_metal"), false, false },
				{ TEXT("door_wood"), EExoBlockFamily::Door, EExoBlockCategory::Construction, FIntVector(1, 1, 2), FIntVector(4, 4, 8), TEXT("SM_Con_door_wood"), false, false },
				{ TEXT("door_metal"), EExoBlockFamily::Door, EExoBlockCategory::Construction, FIntVector(1, 1, 2), FIntVector(4, 4, 8), TEXT("SM_Con_door_metal"), false, false },
				{ TEXT("garage_door"), EExoBlockFamily::GarageDoor, EExoBlockCategory::Construction, FIntVector(3, 1, 3), FIntVector(1, 1, 1), TEXT("SM_Con_garage_door"), true, false },
				{ TEXT("glass_window"), EExoBlockFamily::Window, EExoBlockCategory::Construction, FIntVector(1, 1, 1), FIntVector(4, 4, 4), TEXT("SM_Con_glass_window"), false, false },
				{ TEXT("mech_rotor"), EExoBlockFamily::Rotor, EExoBlockCategory::Control, FIntVector(1, 1, 1), FIntVector(4, 4, 4), TEXT("SM_Con_mech_rotor"), false, true },
				{ TEXT("mech_piston"), EExoBlockFamily::Piston, EExoBlockCategory::Control, FIntVector(1, 1, 1), FIntVector(4, 4, 4), TEXT("SM_Con_mech_piston"), false, true },
				{ TEXT("mech_hinge"), EExoBlockFamily::Hinge, EExoBlockCategory::Control, FIntVector(1, 1, 1), FIntVector(4, 4, 4), TEXT("SM_Con_mech_hinge"), false, true },
			};
			int32 BadNew = 0;
			for (const FNewSpec& N : NewDefs)
			{
				const FExoBlockDef* D = Find(FName(N.Id));
				const FString WantMesh = FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), N.Mesh, N.Mesh);
				if (!D || D->Family != N.Family || D->Category != N.Cat || D->SizeCellsBig != N.Big || D->SizeCellsSmall != N.Small
					|| D->MeshCompletePath != WantMesh || D->bBigGridOnly != N.bBigOnly || D->bFunctional != N.bFunctional
					|| !D->bConductive || D->MassKg <= 0.0f || D->BuoyancyVolumeCm3 <= 0.0f
					|| (N.bBigOnly ? (D->CostSmall.Num() != 0 || IsAllowedOnGrid(*D, 1)) : (D->CostBig.Num() == 0 || D->CostSmall.Num() == 0)))
				{
					++BadNew;
				}
			}
			const FExoBlockDef* RotorD = Find(FName(TEXT("mech_rotor")));
			const FExoBlockDef* PistonD = Find(FName(TEXT("mech_piston")));
			const FExoBlockDef* HingeD = Find(FName(TEXT("mech_hinge")));
			const FString HeadPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_rotor_head.SM_Con_mech_rotor_head");
			const FString RodPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_rod.SM_Con_mech_rod");
			const FString HingeHeadPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_hinge_head.SM_Con_mech_hinge_head");
			const bool bMechFields = RotorD && RotorD->RotorMeshPath == HeadPath && RotorD->RotorOffsetCm.Equals(FVector(50.0, 50.0, 50.0), 0.01) && RotorD->RotorAxis.Equals(FVector(1.0, 0.0, 0.0), 0.01)
				&& PistonD && PistonD->RotorMeshPath == RodPath && PistonD->RotorOffsetCm.Equals(FVector(100.0, 50.0, 50.0), 0.01) && PistonD->RotorAxis.Equals(FVector(1.0, 0.0, 0.0), 0.01)
				&& HingeD && HingeD->RotorMeshPath == HingeHeadPath && HingeD->RotorOffsetCm.Equals(FVector(50.0, 50.0, 50.0), 0.01) && HingeD->RotorAxis.Equals(FVector(0.0, 1.0, 0.0), 0.01);
			const FExoBlockDef* WinD = Find(FName(TEXT("glass_window")));
			const FExoBlockDef* DoorW = Find(FName(TEXT("door_wood")));
			const FExoBlockDef* DoorM = Find(FName(TEXT("door_metal")));
			const FExoBlockDef* PlateW = Find(FName(TEXT("plate_wood")));
			const FExoBlockDef* PlateS = Find(FName(TEXT("plate_stone")));
			const FExoBlockDef* PlateM = Find(FName(TEXT("plate_metal")));
			const bool bStage6Checks = WinD && WinD->Id.ToString().Contains(TEXT("glass"))
				&& DoorW && DoorW->NameRu == TEXT("Деревянная дверь") && DoorW->NameEn == TEXT("Wood Door") && DoorW->DescRu.Contains(TEXT("[F]"))
				&& DoorM && DoorM->NameRu == TEXT("Металлическая дверь") && DoorM->NameEn == TEXT("Metal Door")
				&& PlateW && PlateW->NameRu == TEXT("Деревянная плита") && PlateW->NameEn == TEXT("Wood Plate")
				&& PlateS && PlateS->NameRu == TEXT("Каменная плита") && PlateS->NameEn == TEXT("Stone Plate")
				&& PlateM && PlateM->NameRu == TEXT("Металлическая плита") && PlateM->NameEn == TEXT("Metal Plate")
				&& CostEquals(PlateW->CostBig, { { TEXT("plank"), 2 } }) && CostEquals(PlateS->CostBig, { { TEXT("stone"), 4 } })
				&& CostEquals(PlateM->CostBig, { { TEXT("steel_plate"), 2 } });
			const FExoBlockDef* GarD = Find(FName(TEXT("garage_door")));
			const bool bGarageName = GarD && GarD->NameRu == TEXT("Гаражные ворота") && GarD->NameEn == TEXT("Garage Door");
			Report(BadNew == 0 && bMechFields && bStage6Checks && bGarageName,
				FString::Printf(TEXT("blocks: Stage 6.0 — 3 plates (Plate, Construction, 1x1x1/4x4x4), 2 doors 1x1x2/4x4x8 (Door), garage_door 3x1x3 big-grid-only (GarageDoor), glass_window (Window, id contains 'glass'), mech_rotor/mech_piston/mech_hinge (Rotor/Piston/Hinge, Control, functional, 1x1x1/4x4x4) with rotor/rod/head mesh conventions (%d bad, mech fields %d)"), BadNew, bMechFields ? 1 : 0));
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
			for (int32 Cat = 0; Cat <= static_cast<int32>(EExoBlockCategory::Movement); ++Cat)
			{
				if (CategoryLabel(static_cast<EExoBlockCategory>(Cat)).IsEmpty())
				{
					++EmptyLoc;
				}
			}
			const bool bRoleLabels =
				CategoryLabel(EExoBlockCategory::Construction) == ExoLoc::Tr(TEXT("Строительные блоки"), TEXT("Construction blocks"))
				&& CategoryLabel(EExoBlockCategory::Storage) == ExoLoc::Tr(TEXT("Хранение"), TEXT("Storage"))
				&& CategoryLabel(EExoBlockCategory::Production) == ExoLoc::Tr(TEXT("Производство"), TEXT("Production"))
				&& CategoryLabel(EExoBlockCategory::Energy) == ExoLoc::Tr(TEXT("Энергия"), TEXT("Energy"))
				&& CategoryLabel(EExoBlockCategory::Control) == ExoLoc::Tr(TEXT("Управление"), TEXT("Control"))
				&& CategoryLabel(EExoBlockCategory::Movement) == ExoLoc::Tr(TEXT("Движение"), TEXT("Movement"));
			const bool bFallback = DisplayName(FName(TEXT("unknown_block"))) == TEXT("unknown_block") && Description(FName(TEXT("unknown_block"))).IsEmpty();
			const FExoBlockDef* Ref = Find(FName(TEXT("refiner")));
			const bool bDispatch = Ref && SizeCellsFor(*Ref, 0) == FIntVector(2, 1, 1) && SizeCellsFor(*Ref, 1) == FIntVector(8, 4, 4)
				&& &CostFor(*Ref, 0) == &Ref->CostBig && &CostFor(*Ref, 1) == &Ref->CostSmall && TotalCostUnits(Ref->CostBig) == 17;
			Report(EmptyLoc == 0 && bFallback && bDispatch && bRoleLabels,
				FString::Printf(TEXT("blocks: localized DisplayName/Description/CategoryLabel non-empty (Construction blocks / Storage / Production / Energy / Control / Movement), unknown ids fall back to the id, SizeCellsFor/CostFor dispatch by grid kind (0 Big, 1 Small, %d bad)"), EmptyLoc));
		}

		// ---- 7) Stage 5.8 hydro generator block: big-grid-only large turbine def contract
		{
			const FExoBlockDef* H = Find(FName(TEXT("hydro_generator")));
			const FString WantMesh = TEXT("/Game/Construction/Meshes/SM_Con_hydro_generator.SM_Con_hydro_generator");
			const FString WantRotor = TEXT("/Game/Construction/Meshes/SM_Con_hydro_generator_rotor.SM_Con_hydro_generator_rotor");
			const bool bHydro = H && H->Family == EExoBlockFamily::HydroTurbine && H->Category == EExoBlockCategory::Energy
				&& H->NameRu == TEXT("Гидрогенератор") && H->NameEn == TEXT("Hydro Generator")
				&& !H->DescRu.IsEmpty() && !H->DescEn.IsEmpty()
				&& H->SizeCellsBig == FIntVector(5, 3, 3) && H->bBigGridOnly && IsAllowedOnGrid(*H, 0) && !IsAllowedOnGrid(*H, 1)
				&& H->CostBig.Num() == 6 && H->CostSmall.Num() == 0 && TotalCostUnits(H->CostBig) == 26
				&& H->bFunctional && H->bConductive && H->bGeneratesPower && !H->bConsumesPower && !H->bStoresPower && !H->bStoresItems && !H->bIsPipe
				&& H->PowerPeakW == 3000.0f && H->PowerUseW == 0.0f && H->InputSlots == 0 && H->OutputSlots == 0 && H->Ports.Num() == 0
				&& FMath::IsNearlyEqual(H->MassKg, 3200.0f, 0.01f) && FMath::IsNearlyEqual(H->BuoyancyVolumeCm3, 2400000.0f, 1.0f)
				&& H->MassKg * 1000.0f > H->BuoyancyVolumeCm3 // heavy: sinks
				&& H->MeshCompletePath == WantMesh && H->RotorMeshPath == WantRotor
				&& H->RotorOffsetCm.Equals(FVector(160.0, 150.0, 140.0), 0.001) && H->RotorAxis.Equals(FVector(1.0, 0.0, 0.0), 0.001)
				&& FMath::IsNearlyEqual(H->RotorMaxRadPerSec, 6.0f, 0.001f) && H->IconId == FName(TEXT("block_hydro"));
			Report(bHydro, FString::Printf(TEXT("blocks: Stage 5.8 hydro_generator — Гидрогенератор / Hydro Generator, family HydroTurbine, category Energy, big-grid-only 5x3x3 cells (5 m along flow x 3 m x 3 m, small grid rejected: allowed big=%d small=%d), cost 6 steel_plate + 2 motor + 4 metal_grid + 4 wire + 2 circuit + 8 fasteners (26 units, no small cost), 3000 W peak, 3200 kg / 2.4 M cm3 sinks, mesh SM_Con_hydro_generator, rotor SM_Con_hydro_generator_rotor at (160,150,140) axis +X 6 rad/s, icon block_hydro"),
				H && IsAllowedOnGrid(*H, 0) ? 1 : 0, H && IsAllowedOnGrid(*H, 1) ? 1 : 0));
		}
	}
}
