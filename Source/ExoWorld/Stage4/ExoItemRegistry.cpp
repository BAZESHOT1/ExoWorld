// ExoWorld Stage 4 — static item & crafting recipe registry (Agent CORE).
#include "Stage4/ExoItemRegistry.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Mining/ExoMiningTools.h"
#include "UI/ExoLocalization.h"

#include "HAL/CriticalSection.h"

namespace
{
	FCriticalSection GItemRegistryLock;
	bool GItemRegistryInitialized = false;

	TArray<FExoItemDef> GItems;
	TArray<FExoCraftRecipe> GRecipes;
	TMap<FName, int32> GItemIndexById;
	TMap<FName, int32> GRecipeIndexById;
	// Raw RU / EN strings so DisplayName/Description follow the live UI language (RU is the source stored in the defs).
	TMap<FName, FString> GItemNameEn;
	TMap<FName, FString> GItemDescEn;
	TMap<FName, FString> GRecipeDescEn;

	void AddItem(const TCHAR* Id, const TCHAR* RuName, const TCHAR* EnName, const TCHAR* RuDesc, const TCHAR* EnDesc,
		EExoItemCategory Category, float MassKg, int32 MaxStack, const TCHAR* IconId, const FLinearColor& Tint, int32 Tier = 0,
		const TCHAR* WorldMeshPath = TEXT(""))
	{
		FExoItemDef Def;
		Def.Id = FName(Id);
		Def.Name = FString(RuName);
		Def.Description = FString(RuDesc);
		GItemNameEn.Add(Def.Id, FString(EnName));
		GItemDescEn.Add(Def.Id, FString(EnDesc));
		Def.Category = Category;
		Def.MassKg = MassKg;
		Def.MaxStack = FMath::Max(1, MaxStack);
		Def.IconId = FName(IconId);
		Def.Tint = Tint;
		Def.Tier = Tier;
		Def.WorldMeshPath = WorldMeshPath ? FString(WorldMeshPath) : FString();
		GItemIndexById.Add(Def.Id, GItems.Num());
		GItems.Add(MoveTemp(Def));
	}

	/** Stage 5.2: world mesh path for the 16 craftable components (/Game/Components/Meshes/SM_Comp_<id>). */
	FString CompMeshPath(const TCHAR* Id)
	{
		return FString::Printf(TEXT("/Game/Components/Meshes/SM_Comp_%s.SM_Comp_%s"), Id, Id);
	}

	void AddRecipe(const TCHAR* Id, const TCHAR* RuCategory, const TCHAR* RuDesc, const TCHAR* EnDesc,
		const TCHAR* ResultItemId, int32 ResultCount, std::initializer_list<TPair<const TCHAR*, int32>> Ingredients)
	{
		FExoCraftRecipe Recipe;
		Recipe.Id = FName(Id);
		Recipe.Category = FString(RuCategory);
		Recipe.ResultItemId = FName(ResultItemId);
		Recipe.ResultCount = FMath::Max(1, ResultCount);
		Recipe.Description = FString(RuDesc);
		GRecipeDescEn.Add(Recipe.Id, FString(EnDesc));
		for (const TPair<const TCHAR*, int32>& Ing : Ingredients)
		{
			FExoCraftIngredient Entry;
			Entry.ItemId = FName(Ing.Key);
			Entry.Count = FMath::Max(1, Ing.Value);
			Recipe.Ingredients.Add(Entry);
		}
		GRecipeIndexById.Add(Recipe.Id, GRecipes.Num());
		GRecipes.Add(MoveTemp(Recipe));
	}

	void BuildItemRegistry()
	{
		const FLinearColor WoodBrown(0.48f, 0.31f, 0.17f);
		const FLinearColor StoneGrey(0.50f, 0.50f, 0.53f);
		const FLinearColor ToolSteel(0.62f, 0.65f, 0.70f);

		// ---------------------------------------------------------------- resources
		AddItem(TEXT("soil"), TEXT("Почва"), TEXT("Soil"),
			TEXT("Плодородный грунт, добытый из верхнего слоя земли."), TEXT("Fertile earth dug from the topsoil layer."),
			EExoItemCategory::Resource, 2.0f, 99, TEXT("soil"), FLinearColor(0.34f, 0.25f, 0.16f));
		AddItem(TEXT("sand"), TEXT("Песок"), TEXT("Sand"),
			TEXT("Сыпучий песок с берегов и дюн."), TEXT("Loose sand from banks and dunes."),
			EExoItemCategory::Resource, 1.6f, 99, TEXT("sand"), FLinearColor(0.76f, 0.68f, 0.48f));
		AddItem(TEXT("stone"), TEXT("Камень"), TEXT("Stone"),
			TEXT("Обычная порода — основа первых построек."), TEXT("Common rock — the backbone of early construction."),
			EExoItemCategory::Resource, 2.4f, 99, TEXT("stone"), StoneGrey);
		AddItem(TEXT("wood_log"), TEXT("Бревно"), TEXT("Wood Log"),
			TEXT("Свежесрубленное дерево. Распиливается на доски."), TEXT("Freshly cut timber. Can be split into planks."),
			EExoItemCategory::Resource, 3.0f, 50, TEXT("log"), WoodBrown);
		AddItem(TEXT("plant_fiber"), TEXT("Растительное волокно"), TEXT("Plant Fiber"),
			TEXT("Гибкие волокна из кустарника и травы."), TEXT("Tough fibers gathered from shrubs and grass."),
			EExoItemCategory::Resource, 0.2f, 99, TEXT("fiber"), FLinearColor(0.36f, 0.58f, 0.25f));

		// ---------------------------------------------------------------- ores
		AddItem(TEXT("iron_ore"), TEXT("Железная руда"), TEXT("Iron Ore"),
			TEXT("Бурая руда с высоким содержанием железа."), TEXT("Reddish ore with a high iron content."),
			EExoItemCategory::Ore, 1.8f, 99, TEXT("ore_iron"), FLinearColor(0.58f, 0.44f, 0.36f));
		AddItem(TEXT("copper_ore"), TEXT("Медная руда"), TEXT("Copper Ore"),
			TEXT("Зеленовато-рыжая руда, богатая медью."), TEXT("Green-tinged ore rich in copper."),
			EExoItemCategory::Ore, 1.8f, 99, TEXT("ore_copper"), FLinearColor(0.66f, 0.38f, 0.22f));
		AddItem(TEXT("gold_ore"), TEXT("Золотая руда"), TEXT("Gold Ore"),
			TEXT("Благородный металл в жильной породе."), TEXT("Precious metal locked in vein rock."),
			EExoItemCategory::Ore, 2.2f, 99, TEXT("ore_gold"), FLinearColor(0.86f, 0.70f, 0.24f));
		AddItem(TEXT("silver_ore"), TEXT("Серебряная руда"), TEXT("Silver Ore"),
			TEXT("Светлая руда с серебристым блеском."), TEXT("Pale ore with a silvery sheen."),
			EExoItemCategory::Ore, 2.0f, 99, TEXT("ore_silver"), FLinearColor(0.78f, 0.80f, 0.84f));
		AddItem(TEXT("uranium_ore"), TEXT("Урановая руда"), TEXT("Uranium Ore"),
			TEXT("Тяжёлая руда с зеленоватым свечением."), TEXT("Heavy ore with a faint green glow."),
			EExoItemCategory::Ore, 2.6f, 99, TEXT("ore_uranium"), FLinearColor(0.40f, 0.74f, 0.30f));
		AddItem(TEXT("cobalt_ore"), TEXT("Кобальтовая руда"), TEXT("Cobalt Ore"),
			TEXT("Синяя руда, ценный легирующий компонент."), TEXT("Blue ore, a valuable alloying component."),
			EExoItemCategory::Ore, 2.2f, 99, TEXT("ore_cobalt"), FLinearColor(0.25f, 0.42f, 0.80f));
		AddItem(TEXT("philonite_ore"), TEXT("Филонитовая руда"), TEXT("Philonite Ore"),
			TEXT("Редкий минерал с фиолетовыми кристаллами."), TEXT("Rare mineral with violet crystals."),
			EExoItemCategory::Ore, 2.4f, 99, TEXT("ore_philonite"), FLinearColor(0.68f, 0.32f, 0.84f));

		// ---------------------------------------------------------------- components
		AddItem(TEXT("plank"), TEXT("Доска"), TEXT("Plank"),
			TEXT("Строганая доска для каркасов и блоков."), TEXT("Sawn plank for frames and blocks."),
			EExoItemCategory::Component, 1.2f, 99, TEXT("plank"), FLinearColor(0.62f, 0.45f, 0.26f));
		AddItem(TEXT("stick"), TEXT("Палка"), TEXT("Stick"),
			TEXT("Прочная деревянная палка для инструментов."), TEXT("Sturdy wooden stick for tools."),
			EExoItemCategory::Component, 0.4f, 99, TEXT("stick"), FLinearColor(0.50f, 0.35f, 0.20f));
		AddItem(TEXT("iron_ingot"), TEXT("Железный слиток"), TEXT("Iron Ingot"),
			TEXT("Очищенное железо для крепежа, каркасов и механизмов. Выплавляется в переработчике."), TEXT("Refined iron for fasteners, frames and mechanisms. Smelted in a refiner."),
			EExoItemCategory::Component, 2.5f, 99, TEXT("ingot"), FLinearColor(0.62f, 0.64f, 0.68f));
		AddItem(TEXT("copper_ingot"), TEXT("Медный слиток"), TEXT("Copper Ingot"),
			TEXT("Ковкая медь для проводки и отделки. Выплавляется в переработчике."), TEXT("Malleable copper for wiring and fittings. Smelted in a refiner."),
			EExoItemCategory::Component, 2.4f, 99, TEXT("ingot_copper"), FLinearColor(0.80f, 0.45f, 0.25f));
		AddItem(TEXT("nail"), TEXT("Гвоздь"), TEXT("Nail"),
			TEXT("Маленький железный крепёж."), TEXT("Small iron fastener."),
			EExoItemCategory::Component, 0.05f, 99, TEXT("nail"), FLinearColor(0.70f, 0.72f, 0.76f));
		AddItem(TEXT("frame"), TEXT("Каркас"), TEXT("Frame"),
			TEXT("Лёгкий несущий каркас для строительных блоков."), TEXT("Lightweight structural frame for building blocks."),
			EExoItemCategory::Component, 1.5f, 99, TEXT("frame"), FLinearColor(0.72f, 0.60f, 0.42f));
		AddItem(TEXT("wood_block_item"), TEXT("Деревянный блок"), TEXT("Wooden Block"),
			TEXT("Готовый к установке деревянный блок."), TEXT("A wooden building block ready to place."),
			EExoItemCategory::Component, 4.0f, 99, TEXT("block_wood"), FLinearColor(0.55f, 0.38f, 0.22f));
		AddItem(TEXT("stone_block_item"), TEXT("Каменный блок"), TEXT("Stone Block"),
			TEXT("Готовый к установке каменный блок."), TEXT("A stone building block ready to place."),
			EExoItemCategory::Component, 6.0f, 99, TEXT("block_stone"), FLinearColor(0.50f, 0.50f, 0.52f));

		// ---------------------------------------------------------------- Stage 5 refined metals & components
		AddItem(TEXT("gold_ingot"), TEXT("Золотой слиток"), TEXT("Gold Ingot"),
			TEXT("Очищенное золото для микросхем и точных контактов."), TEXT("Refined gold for circuits and precision contacts."),
			EExoItemCategory::Component, 4.2f, 99, TEXT("ingot_gold"), FLinearColor(0.92f, 0.74f, 0.24f));
		AddItem(TEXT("silver_ingot"), TEXT("Серебряный слиток"), TEXT("Silver Ingot"),
			TEXT("Блестящий серебряный слиток для проводников."), TEXT("Bright silver ingot for conductors."),
			EExoItemCategory::Component, 3.0f, 99, TEXT("ingot_silver"), FLinearColor(0.80f, 0.82f, 0.86f));
		AddItem(TEXT("uranium_ingot"), TEXT("Урановый слиток"), TEXT("Uranium Ingot"),
			TEXT("Плотный слабо светящийся слиток урана."), TEXT("Dense faintly glowing uranium ingot."),
			EExoItemCategory::Component, 5.5f, 99, TEXT("ingot_uranium"), FLinearColor(0.42f, 0.78f, 0.30f));
		AddItem(TEXT("cobalt_ingot"), TEXT("Кобальтовый слиток"), TEXT("Cobalt Ingot"),
			TEXT("Прочный кобальтовый слиток для жаропрочных сплавов."), TEXT("Tough cobalt ingot for heat-resistant alloys."),
			EExoItemCategory::Component, 3.2f, 99, TEXT("ingot_cobalt"), FLinearColor(0.24f, 0.44f, 0.84f));
		AddItem(TEXT("philonite_ingot"), TEXT("Филонитовый слиток"), TEXT("Philonite Ingot"),
			TEXT("Редкий фиолетовый слиток с необычными свойствами."), TEXT("Rare violet ingot with unusual properties."),
			EExoItemCategory::Component, 2.8f, 99, TEXT("ingot_philonite"), FLinearColor(0.68f, 0.34f, 0.86f));
		AddItem(TEXT("steel_plate"), TEXT("Металлическая пластина"), TEXT("Metal Plate"),
			TEXT("Прокатная стальная пластина для корпусов и креплений."), TEXT("Rolled steel plate for housings and brackets."),
			EExoItemCategory::Component, 3.0f, 99, TEXT("steel_plate"), FLinearColor(0.58f, 0.62f, 0.68f), 0, *CompMeshPath(TEXT("steel_plate")));
		AddItem(TEXT("gear"), TEXT("Шестерня"), TEXT("Gear"),
			TEXT("Точёная шестерня для механизмов и моторов."), TEXT("Machined gear for mechanisms and motors."),
			EExoItemCategory::Component, 0.8f, 99, TEXT("gear"), FLinearColor(0.66f, 0.68f, 0.72f), 0, *CompMeshPath(TEXT("gear")));
		AddItem(TEXT("wire"), TEXT("Провод"), TEXT("Wire"),
			TEXT("Отрезок медного провода в изоляции."), TEXT("A length of insulated copper wire."),
			EExoItemCategory::Component, 0.3f, 99, TEXT("wire"), FLinearColor(0.80f, 0.46f, 0.24f), 0, *CompMeshPath(TEXT("wire")));
		AddItem(TEXT("circuit"), TEXT("Микросхема"), TEXT("Circuit"),
			TEXT("Электронная плата для приборов и машин."), TEXT("Electronic board for devices and machines."),
			EExoItemCategory::Component, 0.3f, 99, TEXT("circuit"), FLinearColor(0.20f, 0.62f, 0.38f), 0, *CompMeshPath(TEXT("circuit")));
		AddItem(TEXT("motor"), TEXT("Мотор"), TEXT("Motor"),
			TEXT("Электрический мотор для станков и механизмов."), TEXT("Electric motor for machines and mechanisms."),
			EExoItemCategory::Component, 2.2f, 99, TEXT("motor"), FLinearColor(0.46f, 0.50f, 0.56f), 0, *CompMeshPath(TEXT("motor")));

		// ---------------------------------------------------------------- Stage 5.2 regular components (assembler)
		AddItem(TEXT("metal_pipe"), TEXT("Металлическая труба"), TEXT("Metal Pipe"),
			TEXT("Сварная стальная труба для каркасов, трубопроводов и механизмов."), TEXT("Welded steel pipe for frames, piping and mechanisms."),
			EExoItemCategory::Component, 1.8f, 99, TEXT("comp_metal_pipe"), FLinearColor(0.58f, 0.62f, 0.68f), 0, *CompMeshPath(TEXT("metal_pipe")));
		AddItem(TEXT("metal_grid"), TEXT("Металлическая решётка"), TEXT("Metal Grating"),
			TEXT("Лёгкая решётчатая панель: прочная, но почти не задерживает воздух."), TEXT("Lightweight grating panel: strong yet nearly transparent to airflow."),
			EExoItemCategory::Component, 1.5f, 99, TEXT("comp_metal_grid"), FLinearColor(0.60f, 0.64f, 0.70f), 0, *CompMeshPath(TEXT("metal_grid")));
		AddItem(TEXT("copper_coil"), TEXT("Медная катушка"), TEXT("Copper Coil"),
			TEXT("Обмотка из медного провода для моторов, катушек и электроники."), TEXT("Winding of copper wire for motors, coils and electronics."),
			EExoItemCategory::Component, 0.9f, 99, TEXT("comp_copper_coil"), FLinearColor(0.80f, 0.46f, 0.24f), 0, *CompMeshPath(TEXT("copper_coil")));
		AddItem(TEXT("bearing"), TEXT("Подшипник"), TEXT("Bearing"),
			TEXT("Точёный подшипник качения для валов и вращающихся узлов."), TEXT("Precision ball bearing for shafts and rotating assemblies."),
			EExoItemCategory::Component, 0.6f, 99, TEXT("comp_bearing"), FLinearColor(0.72f, 0.75f, 0.80f), 0, *CompMeshPath(TEXT("bearing")));
		AddItem(TEXT("fasteners"), TEXT("Крепёж"), TEXT("Fasteners"),
			TEXT("Комплект болтов, гаек и заклёпок для сборки блоков."), TEXT("Assorted bolts, nuts and rivets for assembling blocks."),
			EExoItemCategory::Component, 0.3f, 99, TEXT("comp_fasteners"), FLinearColor(0.66f, 0.68f, 0.72f), 0, *CompMeshPath(TEXT("fasteners")));

		// ---------------------------------------------------------------- Stage 5.2 rare components (advanced assembler only)
		AddItem(TEXT("servo_drive"), TEXT("Сервопривод"), TEXT("Servo Drive"),
			TEXT("Точный привод с обратной связью для роботов и продвинутых механизмов."), TEXT("Precision feedback actuator for robotics and advanced mechanisms."),
			EExoItemCategory::Component, 1.8f, 99, TEXT("comp_servo_drive"), FLinearColor(0.90f, 0.40f, 0.20f), 0, *CompMeshPath(TEXT("servo_drive")));
		AddItem(TEXT("energy_cell"), TEXT("Энергоячейка"), TEXT("Energy Cell"),
			TEXT("Компактный накопитель энергии повышенной ёмкости."), TEXT("Compact high-density energy storage cell."),
			EExoItemCategory::Component, 2.4f, 99, TEXT("comp_energy_cell"), FLinearColor(0.25f, 0.80f, 0.55f), 0, *CompMeshPath(TEXT("energy_cell")));
		AddItem(TEXT("composite_plate"), TEXT("Композитная пластина"), TEXT("Composite Plate"),
			TEXT("Многослойная пластина из стали и кобальтового сплава: лёгкая и прочная."), TEXT("Layered steel-cobalt alloy plate: light and tough."),
			EExoItemCategory::Component, 1.6f, 99, TEXT("comp_composite_plate"), FLinearColor(0.35f, 0.42f, 0.52f), 0, *CompMeshPath(TEXT("composite_plate")));
		AddItem(TEXT("philonite_core"), TEXT("Филонитовое ядро"), TEXT("Philonite Core"),
			TEXT("Редкий филонитовый преобразователь — сердце ионных двигателей."), TEXT("Rare philonite converter — the heart of ion thrusters."),
			EExoItemCategory::Component, 1.2f, 99, TEXT("comp_philonite_core"), FLinearColor(0.68f, 0.34f, 0.90f), 0, *CompMeshPath(TEXT("philonite_core")));
		AddItem(TEXT("gyro_stabilizer"), TEXT("Гиростабилизатор"), TEXT("Gyro Stabilizer"),
			TEXT("Высокоточный гироскоп для стабилизации полёта и движения."), TEXT("High-precision gyroscope for flight and movement stabilization."),
			EExoItemCategory::Component, 2.8f, 99, TEXT("comp_gyro_stabilizer"), FLinearColor(0.30f, 0.60f, 0.88f), 0, *CompMeshPath(TEXT("gyro_stabilizer")));
		AddItem(TEXT("ion_thruster"), TEXT("Ионный двигатель"), TEXT("Ion Thruster"),
			TEXT("Элитный ионный двигатель для реактивного полёта."), TEXT("Elite ion thruster for jet-powered flight."),
			EExoItemCategory::Component, 3.4f, 99, TEXT("comp_ion_thruster"), FLinearColor(0.55f, 0.70f, 0.95f), 0, *CompMeshPath(TEXT("ion_thruster")));

		// ---------------------------------------------------------------- Stage 5.8 silicon / glass chain
		// silicon: refiner product (2 sand -> 1 silicon); glass: assembler (2 silicon -> 1 glass); solar_cell: assembler
		// (2 silicon + 1 wire -> 2 solar_cell); processor: advanced assembler (2 silicon + 1 circuit + 2 wire -> 1);
		// circuit (Микросхема / Circuit) additionally requires 1 silicon. No SM_Comp_* world mesh (drops as a tinted cube).
		AddItem(TEXT("silicon"), TEXT("Кремний"), TEXT("Silicon"),
			TEXT("Кристаллический кремний, полученный восстановлением песка. Сырьё для стекла, микросхем и солнечных элементов."),
			TEXT("Crystalline silicon reduced from sand. Raw material for glass, microchips and solar cells."),
			EExoItemCategory::Component, 1.2f, 99, TEXT("silicon"), FLinearColor(0.56f, 0.64f, 0.76f));
		AddItem(TEXT("glass"), TEXT("Стекло"), TEXT("Glass"),
			TEXT("Листовое стекло, сваренное из кремния. Идёт на стеклянные блоки и стены."),
			TEXT("Sheet glass made from silicon. Used for glass blocks and walls."),
			EExoItemCategory::Component, 0.8f, 99, TEXT("glass"), FLinearColor(0.56f, 0.84f, 0.86f));
		AddItem(TEXT("solar_cell"), TEXT("Кремниевый фотоэлемент"), TEXT("Photovoltaic Cell"),
			TEXT("Кремниевый фотоэлемент для солнечных панелей и энергосистем."),
			TEXT("Silicon photovoltaic cell for solar panels and power systems."),
			EExoItemCategory::Component, 0.25f, 99, TEXT("solar_cell"), FLinearColor(0.16f, 0.30f, 0.62f));
		AddItem(TEXT("processor"), TEXT("Процессор"), TEXT("Processor"),
			TEXT("Продвинутый кремниевый процессор для автоматики, энергетики и транспорта."),
			TEXT("Advanced silicon processor for automation, power systems and vehicles."),
			EExoItemCategory::Component, 0.4f, 99, TEXT("processor"), FLinearColor(0.30f, 0.56f, 0.92f));

		// ---------------------------------------------------------------- tools
		AddItem(TEXT("tool_axe"), TEXT("Топор"), TEXT("Axe"),
			TEXT("Рубит деревья и кустарник. [ЛКМ] — удар. С топором в руках урон 34, голыми руками 10, другим инструментом 8."), TEXT("Chops trees and shrubs. [LMB] to swing. Damage 34 with the axe in hand, 10 with bare hands, 8 with any other tool."),
			EExoItemCategory::Tool, 2.2f, 1, TEXT("tool_axe"), FLinearColor(0.60f, 0.42f, 0.24f), 1);
		AddItem(TEXT("tool_pickaxe"), TEXT("Кирка"), TEXT("Pickaxe"),
			TEXT("Дробит породу и добывает руду. [ЛКМ] — удар. Кирка добывает любые материалы, но в 1.6 раза медленнее базового времени и медленнее буров; без неё руками можно копать только рыхлые грунт и песок."), TEXT("Breaks rock and mines ore. [LMB] to strike. Mines every material but takes 1.6x the base mining time (slower than drills); bare hands can only dig loose soil and sand."),
			EExoItemCategory::Tool, 2.6f, 1, TEXT("tool_pickaxe"), ToolSteel, 1);
		AddItem(TEXT("tool_mallet"), TEXT("Киянка"), TEXT("Mallet"),
			TEXT("Достраивает возведённые блоки. [ЛКМ] — удар по блоку."), TEXT("Completes placed blocks. [LMB] to strike a block."),
			EExoItemCategory::Tool, 1.4f, 1, TEXT("tool_mallet"), FLinearColor(0.68f, 0.52f, 0.34f), 2);
		AddItem(TEXT("tool_borer"), TEXT("Пульсовый бур"), TEXT("Pulse Borer"),
			TEXT("Компактный импульсный бур. Сбалансированный сферический забой (радиус 90 см) для точной разведки и стабильной добычи любых материалов. [ЛКМ] — бурить."), TEXT("Compact pulse borer. Balanced sphere carve (90 cm radius) for precise prospecting and steady mining of every material. [LMB] to drill."),
			EExoItemCategory::Tool, 3.0f, 1, TEXT("tool_drill_1"), FLinearColor(0.36f, 0.68f, 0.86f), 1);
		AddItem(TEXT("tool_widebore"), TEXT("Широкий бур"), TEXT("Wide Bore"),
			TEXT("Широкозахватный бур. Большая сфера (радиус 135 см) с повышенной мощностью: рыхлые породы и песок поддаются быстро, но перезарядка дольше. [ЛКМ] — бурить."), TEXT("Wide-bore emitter. Big sphere (135 cm radius) with more power; weak roofs and sand give way quickly, at a slower cooldown. [LMB] to drill."),
			EExoItemCategory::Tool, 3.6f, 1, TEXT("tool_drill_2"), FLinearColor(0.90f, 0.60f, 0.24f), 2);
		AddItem(TEXT("tool_tunnel"), TEXT("Тоннельный бур"), TEXT("Tunnel Cutter"),
			TEXT("Капсульный резак (радиус 82 см, длина 220 см), прокладывающий прямой тоннель по направлению взгляда. Наибольшая мощность среди буров. [ЛКМ] — бурить."), TEXT("Capsule cutter (82 cm radius, 220 cm long) that drives a straight tunnel along the dig direction. Highest power of all drills. [LMB] to drill."),
			EExoItemCategory::Tool, 4.2f, 1, TEXT("tool_drill_3"), FLinearColor(0.62f, 0.46f, 0.90f), 3);
		AddItem(TEXT("tool_directional"), TEXT("Направленный бур"), TEXT("Directional Drill"),
			TEXT("Точный направленный бур (радиус 75 см, длина 260 см): глубокий забой в породу с минимальным сопутствующим разрушением. [ЛКМ] — бурить."), TEXT("Focused directional drill (75 cm radius, 260 cm long) that reaches deep into a rock face with little collateral. [LMB] to drill."),
			EExoItemCategory::Tool, 3.8f, 1, TEXT("tool_drill_4"), FLinearColor(0.84f, 0.34f, 0.34f), 4);
		AddItem(TEXT("water_skin"), TEXT("Фляга с водой"), TEXT("Waterskin"),
			TEXT("Кожаная фляга для воды в долгих походах."), TEXT("Leather waterskin for long expeditions."),
			EExoItemCategory::Misc, 0.6f, 1, TEXT("misc"), FLinearColor(0.30f, 0.50f, 0.70f));
		// Stage 5.8 (Agent LIGHTS): handheld flashlight tool — a strong local spot light while held; it runs on its
		// own cell and never draws from the base power network / batteries (no energy consumption of any kind).
		AddItem(TEXT("flashlight"), TEXT("Фонарик"), TEXT("Flashlight"),
			TEXT("Ручной светодиодный фонарик с дальним лучом. [T] — включить/выключить, когда он в руке. Работает от собственной батарейки и не расходует энергию базы."),
			TEXT("Handheld LED flashlight with a long beam. [T] toggles it while held. Runs on its own battery and consumes no base energy."),
			EExoItemCategory::Tool, 0.4f, 1, TEXT("flashlight"), FLinearColor(0.95f, 0.80f, 0.42f), 1, TEXT("/Game/Construction/Meshes/SM_Con_flashlight.SM_Con_flashlight"));

		// ---------------------------------------------------------------- edible foods (Stage 5)
		AddItem(TEXT("berries"), TEXT("Ягоды"), TEXT("Berries"),
			TEXT("Сочные лесные ягоды. Утоляют голод и жажду: +2 здоровья, +12 воды, +8 энергии."),
			TEXT("Juicy forest berries. A quick bite: +2 health, +12 water, +8 energy."),
			EExoItemCategory::Misc, 0.2f, 99, TEXT("berries"), FLinearColor(0.82f, 0.16f, 0.24f));
		AddItem(TEXT("mushroom"), TEXT("Грибы"), TEXT("Mushrooms"),
			TEXT("Съедобные лесные грибы. Сытный перекус: +4 здоровья, +6 воды, +6 энергии."),
			TEXT("Edible forest mushrooms. A hearty snack: +4 health, +6 water, +6 energy."),
			EExoItemCategory::Misc, 0.15f, 99, TEXT("mushroom"), FLinearColor(0.72f, 0.62f, 0.48f));

		// ---------------------------------------------------------------- recipes (player crafting only;
		// ingots are refiner products now — see ExoIndustry::Recipes() — and stay out of this table).
		const TCHAR* Materials = TEXT("Материалы");
		const TCHAR* Tools = TEXT("Инструменты");

		AddRecipe(TEXT("plank"), Materials,
			TEXT("Распилить бревно на шесть досок."), TEXT("Saw one log into six planks."),
			TEXT("plank"), 6, { {TEXT("wood_log"), 1} });
		AddRecipe(TEXT("stick"), Materials,
			TEXT("Нащепить палок из доски."), TEXT("Whittle sticks from a plank."),
			TEXT("stick"), 2, { {TEXT("plank"), 1} });
		AddRecipe(TEXT("frame"), Materials,
			TEXT("Собрать каркас из досок и палок."), TEXT("Assemble a frame from planks and sticks."),
			TEXT("frame"), 1, { {TEXT("plank"), 2}, {TEXT("stick"), 2} });
		AddRecipe(TEXT("wood_block_item"), Materials,
			TEXT("Сколотить деревянный строительный блок."), TEXT("Nail together a wooden building block."),
			TEXT("wood_block_item"), 1, { {TEXT("plank"), 6} });
		AddRecipe(TEXT("stone_block_item"), Materials,
			TEXT("Вырубить каменный строительный блок."), TEXT("Cut a stone building block."),
			TEXT("stone_block_item"), 1, { {TEXT("stone"), 12} });
		AddRecipe(TEXT("nail"), Materials,
			TEXT("Нарезать четыре гвоздя из железного слитка."), TEXT("Cut four nails from an iron ingot."),
			TEXT("nail"), 4, { {TEXT("iron_ingot"), 1} });
		AddRecipe(TEXT("tool_mallet"), Tools,
			TEXT("Деревянная киянка для достройки блоков."), TEXT("Wooden mallet for completing placed blocks."),
			TEXT("tool_mallet"), 1, { {TEXT("stick"), 2}, {TEXT("plank"), 4} });
		AddRecipe(TEXT("tool_axe"), Tools,
			TEXT("Топор для рубки деревьев — валка идёт быстрее."), TEXT("Axe for chopping trees — felling goes faster."),
			TEXT("tool_axe"), 1, { {TEXT("stick"), 2}, {TEXT("stone"), 3} });
		AddRecipe(TEXT("tool_pickaxe"), Tools,
			TEXT("Кирка для добычи породы и руды — кирка ускоряет добычу."), TEXT("Pickaxe for mining rock and ore — speeds up mining."),
			TEXT("tool_pickaxe"), 1, { {TEXT("stick"), 2}, {TEXT("stone"), 4} });
		// Stage 5.1: craftable drills (the starting kit has no drills; Q picks the fastest owned mining tool).
		AddRecipe(TEXT("tool_borer"), Tools,
			TEXT("Собрать пульсовый бур из палок, железных слитков и шестерни."), TEXT("Assemble a Pulse Borer from sticks, iron ingots and a gear."),
			TEXT("tool_borer"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1} });
		AddRecipe(TEXT("tool_widebore"), Tools,
			TEXT("Собрать широкий бур из палок, железных слитков, шестерни и микросхемы."), TEXT("Assemble a Wide Bore from sticks, iron ingots, a gear and a circuit."),
			TEXT("tool_widebore"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1}, {TEXT("circuit"), 1} });
		AddRecipe(TEXT("tool_tunnel"), Tools,
			TEXT("Собрать тоннельный бур из железных слитков, шестерён, микросхемы, мотора и сервопривода."), TEXT("Assemble a Tunnel Cutter from iron ingots, gears, a circuit, a motor and a servo drive."),
			TEXT("tool_tunnel"), 1, { {TEXT("iron_ingot"), 3}, {TEXT("gear"), 2}, {TEXT("circuit"), 1}, {TEXT("motor"), 1}, {TEXT("servo_drive"), 1} });
		AddRecipe(TEXT("tool_directional"), Tools,
			TEXT("Собрать направленный бур из металлических пластин, шестерён, микросхем, мотора, энергоячейки, композитной пластины и сервопривода."), TEXT("Assemble a Directional Drill from metal plates, gears, circuits, a motor, an energy cell, a composite plate and a servo drive."),
			TEXT("tool_directional"), 1, { {TEXT("steel_plate"), 2}, {TEXT("gear"), 2}, {TEXT("circuit"), 2}, {TEXT("motor"), 1}, {TEXT("energy_cell"), 1}, {TEXT("composite_plate"), 1}, {TEXT("servo_drive"), 1} });
		// Stage 5.8 (Agent LIGHTS): handheld flashlight (glass lens + wire + energy cell). Consumes no base energy.
		AddRecipe(TEXT("flashlight"), Tools,
			TEXT("Собрать фонарик из стекла, проводов и энергоячейки. Не расходует энергию базы."), TEXT("Assemble a flashlight from glass, wire and an energy cell. Consumes no base energy."),
			TEXT("flashlight"), 1, { {TEXT("glass"), 1}, {TEXT("wire"), 2}, {TEXT("energy_cell"), 1} });
	}
}

namespace ExoItems
{
	void EnsureInit()
	{
		if (GItemRegistryInitialized)
		{
			return;
		}
		FScopeLock Lock(&GItemRegistryLock);
		if (GItemRegistryInitialized)
		{
			return;
		}
		GItems.Reset();
		GRecipes.Reset();
		GItemIndexById.Reset();
		GRecipeIndexById.Reset();
		GItemNameEn.Reset();
		GItemDescEn.Reset();
		GRecipeDescEn.Reset();
		BuildItemRegistry();
		GItemRegistryInitialized = true;
	}

	const TArray<FExoItemDef>& All()
	{
		EnsureInit();
		return GItems;
	}

	const FExoItemDef* Find(FName Id)
	{
		EnsureInit();
		if (Id.IsNone())
		{
			return nullptr;
		}
		const int32* Index = GItemIndexById.Find(Id);
		return (Index && GItems.IsValidIndex(*Index)) ? &GItems[*Index] : nullptr;
	}

	const TArray<FExoCraftRecipe>& Recipes()
	{
		EnsureInit();
		return GRecipes;
	}

	const FExoCraftRecipe* FindRecipe(FName Id)
	{
		EnsureInit();
		if (Id.IsNone())
		{
			return nullptr;
		}
		const int32* Index = GRecipeIndexById.Find(Id);
		return (Index && GRecipes.IsValidIndex(*Index)) ? &GRecipes[*Index] : nullptr;
	}

	FString CategoryLabel(EExoItemCategory Category)
	{
		switch (Category)
		{
		case EExoItemCategory::Resource:  return EXOLOC("Ресурсы", "Resources");
		case EExoItemCategory::Ore:       return EXOLOC("Руды", "Ores");
		case EExoItemCategory::Component: return EXOLOC("Компоненты", "Components");
		case EExoItemCategory::Tool:      return EXOLOC("Инструменты", "Tools");
		case EExoItemCategory::Misc:
		default:                          return EXOLOC("Прочее", "Misc");
		}
	}

	FString DisplayName(FName ItemId)
	{
		if (const FExoItemDef* Def = Find(ItemId))
		{
			if (ExoLoc::GetLanguage() == EExoLanguage::English)
			{
				if (const FString* En = GItemNameEn.Find(ItemId))
				{
					return *En;
				}
			}
			return Def->Name;
		}
		return ItemId.ToString();
	}

	FString Description(FName ItemId)
	{
		if (const FExoItemDef* Def = Find(ItemId))
		{
			if (ExoLoc::GetLanguage() == EExoLanguage::English)
			{
				if (const FString* En = GItemDescEn.Find(ItemId))
				{
					return *En;
				}
			}
			return Def->Description;
		}
		return FString();
	}

	FString RecipeDescription(const FExoCraftRecipe& Recipe)
	{
		if (ExoLoc::GetLanguage() == EExoLanguage::English)
		{
			if (const FString* En = GRecipeDescEn.Find(Recipe.Id))
			{
				return *En;
			}
		}
		return Recipe.Description;
	}

	FString RecipeCategoryLabel(const FExoCraftRecipe& Recipe)
	{
		if (Recipe.Category == TEXT("Материалы"))
		{
			return EXOLOC("Материалы", "Materials");
		}
		if (Recipe.Category == TEXT("Инструменты"))
		{
			return EXOLOC("Инструменты", "Tools");
		}
		return Recipe.Category;
	}

	bool IsEdible(FName ItemId)
	{
		return ItemId == FName(TEXT("berries")) || ItemId == FName(TEXT("mushroom"));
	}

	void ApplyFoodEffect(FName ItemId, float& InOutHealth, float& InOutWater, float& InOutEnergy)
	{
		if (ItemId == FName(TEXT("berries")))
		{
			InOutHealth += 2.0f;
			InOutWater += 12.0f;
			InOutEnergy += 8.0f;
		}
		else if (ItemId == FName(TEXT("mushroom")))
		{
			InOutHealth += 4.0f;
			InOutWater += 6.0f;
			InOutEnergy += 6.0f;
		}
		InOutHealth = FMath::Clamp(InOutHealth, 0.0f, 100.0f);
		InOutWater = FMath::Clamp(InOutWater, 0.0f, 100.0f);
		InOutEnergy = FMath::Clamp(InOutEnergy, 0.0f, 100.0f);
	}

	void Stage5SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Report = [&OutPass, &OutFail](bool bOk, const FString& Line)
		{
			if (bOk)
			{
				OutPass.Add(Line);
			}
			else
			{
				OutFail.Add(Line);
			}
		};

		EnsureInit();
		const TArray<FExoCraftRecipe>& RecipeList = Recipes();

		// ---- 1) new Stage 5 items: id -> icon id (exact contract)
		struct FNewItemSpec { const TCHAR* Id; const TCHAR* Icon; };
		const FNewItemSpec NewItems[] = {
			{ TEXT("gold_ingot"), TEXT("ingot_gold") },
			{ TEXT("silver_ingot"), TEXT("ingot_silver") },
			{ TEXT("uranium_ingot"), TEXT("ingot_uranium") },
			{ TEXT("cobalt_ingot"), TEXT("ingot_cobalt") },
			{ TEXT("philonite_ingot"), TEXT("ingot_philonite") },
			{ TEXT("steel_plate"), TEXT("steel_plate") },
			{ TEXT("gear"), TEXT("gear") },
			{ TEXT("wire"), TEXT("wire") },
			{ TEXT("circuit"), TEXT("circuit") },
			{ TEXT("motor"), TEXT("motor") },
		};
		int32 BadNewItems = 0;
		for (const FNewItemSpec& Spec : NewItems)
		{
			const FExoItemDef* Def = Find(FName(Spec.Id));
			if (!Def || Def->Category != EExoItemCategory::Component || Def->IconId != FName(Spec.Icon)
				|| Def->Name.IsEmpty() || Def->Description.IsEmpty() || Def->Name == FString(Spec.Id)
				|| !(Def->MassKg > 0.0f) || Def->MaxStack < 1)
			{
				++BadNewItems;
			}
		}
		Report(BadNewItems == 0, FString::Printf(TEXT("Stage 5 crafting: 10 new component items resolve with exact icon ids, RU/EN names, descriptions, mass and stack (%d bad)"), BadNewItems));

		// ---- 1b) Stage 5.2 component roster (16 components total: 5 existing + 11 new) — names, icons, mass, world meshes
		struct FCompSpec
		{
			const TCHAR* Id; const TCHAR* Icon; const TCHAR* RuName; const TCHAR* EnName; float Mass;
		};
		const FCompSpec CompSpecs[] = {
			{ TEXT("steel_plate"), TEXT("steel_plate"), TEXT("Металлическая пластина"), TEXT("Metal Plate"), 3.0f },
			{ TEXT("gear"), TEXT("gear"), TEXT("Шестерня"), TEXT("Gear"), 0.8f },
			{ TEXT("wire"), TEXT("wire"), TEXT("Провод"), TEXT("Wire"), 0.3f },
			{ TEXT("circuit"), TEXT("circuit"), TEXT("Микросхема"), TEXT("Circuit"), 0.3f },
			{ TEXT("motor"), TEXT("motor"), TEXT("Мотор"), TEXT("Motor"), 2.2f },
			{ TEXT("metal_pipe"), TEXT("comp_metal_pipe"), TEXT("Металлическая труба"), TEXT("Metal Pipe"), 1.8f },
			{ TEXT("metal_grid"), TEXT("comp_metal_grid"), TEXT("Металлическая решётка"), TEXT("Metal Grating"), 1.5f },
			{ TEXT("copper_coil"), TEXT("comp_copper_coil"), TEXT("Медная катушка"), TEXT("Copper Coil"), 0.9f },
			{ TEXT("bearing"), TEXT("comp_bearing"), TEXT("Подшипник"), TEXT("Bearing"), 0.6f },
			{ TEXT("fasteners"), TEXT("comp_fasteners"), TEXT("Крепёж"), TEXT("Fasteners"), 0.3f },
			{ TEXT("servo_drive"), TEXT("comp_servo_drive"), TEXT("Сервопривод"), TEXT("Servo Drive"), 1.8f },
			{ TEXT("energy_cell"), TEXT("comp_energy_cell"), TEXT("Энергоячейка"), TEXT("Energy Cell"), 2.4f },
			{ TEXT("composite_plate"), TEXT("comp_composite_plate"), TEXT("Композитная пластина"), TEXT("Composite Plate"), 1.6f },
			{ TEXT("philonite_core"), TEXT("comp_philonite_core"), TEXT("Филонитовое ядро"), TEXT("Philonite Core"), 1.2f },
			{ TEXT("gyro_stabilizer"), TEXT("comp_gyro_stabilizer"), TEXT("Гиростабилизатор"), TEXT("Gyro Stabilizer"), 2.8f },
			{ TEXT("ion_thruster"), TEXT("comp_ion_thruster"), TEXT("Ионный двигатель"), TEXT("Ion Thruster"), 3.4f },
		};
		int32 BadCompItems = 0;
		const EExoLanguage PrevLang = ExoLoc::GetLanguage();
		ExoLoc::SetLanguage(EExoLanguage::Russian);
		for (const FCompSpec& Spec : CompSpecs)
		{
			const FExoItemDef* Def = Find(FName(Spec.Id));
			const FString WantMesh = FString::Printf(TEXT("/Game/Components/Meshes/SM_Comp_%s.SM_Comp_%s"), Spec.Id, Spec.Id);
			if (!Def || Def->Category != EExoItemCategory::Component || Def->IconId != FName(Spec.Icon)
				|| Def->Name != FString(Spec.RuName) || Def->MaxStack != 99
				|| !FMath::IsNearlyEqual(Def->MassKg, Spec.Mass, 0.001f) || !(Def->MassKg >= 0.3f && Def->MassKg <= 6.0f)
				|| Def->Description.IsEmpty() || Def->WorldMeshPath != WantMesh)
			{
				++BadCompItems;
			}
		}
		// EN names: switch language and verify DisplayName returns the English strings.
		ExoLoc::SetLanguage(EExoLanguage::English);
		for (const FCompSpec& Spec : CompSpecs)
		{
			if (DisplayName(FName(Spec.Id)) != FString(Spec.EnName) || Description(FName(Spec.Id)).IsEmpty())
			{
				++BadCompItems;
			}
		}
		ExoLoc::SetLanguage(PrevLang);
		int32 CompCount = 0;
		for (const FExoItemDef& Def : GItems)
		{
			if (Def.Category == EExoItemCategory::Component && Def.WorldMeshPath.StartsWith(TEXT("/Game/Components/Meshes/SM_Comp_")))
			{
				++CompCount;
			}
		}
		// Stage 5.8: 4 silicon-chain component items (+4 -> 55 total; no SM_Comp_* world mesh, they drop as tinted cubes).
		int32 BadSiliconItems = 0;
		for (const TCHAR* Id : { TEXT("silicon"), TEXT("glass"), TEXT("solar_cell"), TEXT("processor") })
		{
			const FExoItemDef* Def = Find(FName(Id));
			if (!Def || Def->Category != EExoItemCategory::Component || Def->IconId != FName(Id) || Def->Name.IsEmpty()
				|| Def->Description.IsEmpty() || Def->Name == FString(Id) || !(Def->MassKg > 0.0f) || Def->MaxStack != 99
				|| !Def->WorldMeshPath.IsEmpty())
			{
				++BadSiliconItems;
			}
		}
		Report(BadCompItems == 0 && CompCount == 16 && BadSiliconItems == 0 && GItems.Num() == 56,
			FString::Printf(TEXT("Stage 5.2/5.8 crafting: 16 craftable components with SM_Comp_* meshes + 4 silicon-chain components (silicon, glass, solar_cell, processor: icon == id, positive mass, stack 99); 56 items total incl. the flashlight tool (%d bad, %d silicon bad, %d comps, %d items)"), BadCompItems, BadSiliconItems, CompCount, GItems.Num()));

		// ---- 2) legacy items kept (ids used by blocks / industry / starting kit)
		const TCHAR* KeptItems[] = {
			TEXT("stone"), TEXT("wood_log"), TEXT("plank"), TEXT("stick"), TEXT("frame"), TEXT("nail"),
			TEXT("iron_ingot"), TEXT("copper_ingot"), TEXT("wood_block_item"), TEXT("stone_block_item"),
			TEXT("iron_ore"), TEXT("copper_ore"), TEXT("gold_ore"), TEXT("silver_ore"), TEXT("uranium_ore"),
			TEXT("cobalt_ore"), TEXT("philonite_ore"), TEXT("tool_axe"), TEXT("tool_pickaxe"), TEXT("tool_mallet")
		};
		int32 MissingKept = 0;
		for (const TCHAR* Id : KeptItems)
		{
			if (!Find(FName(Id)))
			{
				++MissingKept;
			}
		}
		Report(MissingKept == 0, FString::Printf(TEXT("Stage 5 crafting: existing resource/ore/component/tool item ids kept (%d missing of %d)"), MissingKept, static_cast<int32>(UE_ARRAY_COUNT(KeptItems))));

		// ---- 3) recipe table: exact yields + ingredients, no duplicate ids, every reference resolves
		struct FExpIng { const TCHAR* Id; int32 Count; };
		auto RecipeIs = [](const TCHAR* RecipeId, const TCHAR* ResultId, int32 ResultCount, std::initializer_list<FExpIng> Expected) -> bool
		{
			const FExoCraftRecipe* R = FindRecipe(FName(RecipeId));
			if (!R || R->ResultItemId != FName(ResultId) || R->ResultCount != ResultCount || R->Ingredients.Num() != static_cast<int32>(Expected.size()))
			{
				return false;
			}
			for (const FExpIng& E : Expected)
			{
				bool bFound = false;
				for (const FExoCraftIngredient& Ing : R->Ingredients)
				{
					if (Ing.ItemId == FName(E.Id) && Ing.Count == E.Count)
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
		};
		const bool bExactRecipes =
			RecipeIs(TEXT("plank"), TEXT("plank"), 6, { {TEXT("wood_log"), 1} })
			&& RecipeIs(TEXT("stick"), TEXT("stick"), 2, { {TEXT("plank"), 1} })
			&& RecipeIs(TEXT("frame"), TEXT("frame"), 1, { {TEXT("plank"), 2}, {TEXT("stick"), 2} })
			&& RecipeIs(TEXT("tool_axe"), TEXT("tool_axe"), 1, { {TEXT("stick"), 2}, {TEXT("stone"), 3} })
			&& RecipeIs(TEXT("tool_pickaxe"), TEXT("tool_pickaxe"), 1, { {TEXT("stick"), 2}, {TEXT("stone"), 4} })
			&& RecipeIs(TEXT("tool_mallet"), TEXT("tool_mallet"), 1, { {TEXT("stick"), 2}, {TEXT("plank"), 4} })
			&& RecipeIs(TEXT("wood_block_item"), TEXT("wood_block_item"), 1, { {TEXT("plank"), 6} })
			&& RecipeIs(TEXT("stone_block_item"), TEXT("stone_block_item"), 1, { {TEXT("stone"), 12} })
			&& RecipeIs(TEXT("nail"), TEXT("nail"), 4, { {TEXT("iron_ingot"), 1} })
			// Stage 5.1 drill recipes (Agent TOOLS)
			&& RecipeIs(TEXT("tool_borer"), TEXT("tool_borer"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1} })
			&& RecipeIs(TEXT("tool_widebore"), TEXT("tool_widebore"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1}, {TEXT("circuit"), 1} })
			&& RecipeIs(TEXT("tool_tunnel"), TEXT("tool_tunnel"), 1, { {TEXT("iron_ingot"), 3}, {TEXT("gear"), 2}, {TEXT("circuit"), 1}, {TEXT("motor"), 1}, {TEXT("servo_drive"), 1} })
			&& RecipeIs(TEXT("tool_directional"), TEXT("tool_directional"), 1, { {TEXT("steel_plate"), 2}, {TEXT("gear"), 2}, {TEXT("circuit"), 2}, {TEXT("motor"), 1}, {TEXT("energy_cell"), 1}, {TEXT("composite_plate"), 1}, {TEXT("servo_drive"), 1} });
		TSet<FName> SeenRecipes;
		int32 BadRefs = 0;
		for (const FExoCraftRecipe& R : RecipeList)
		{
			if (SeenRecipes.Contains(R.Id))
			{
				++BadRefs;
			}
			SeenRecipes.Add(R.Id);
			if (!Find(R.ResultItemId) || R.ResultCount < 1 || R.Category.IsEmpty() || R.Description.IsEmpty())
			{
				++BadRefs;
			}
			for (const FExoCraftIngredient& Ing : R.Ingredients)
			{
				if (!Find(Ing.ItemId) || Ing.Count < 1)
				{
					++BadRefs;
				}
			}
		}
		Report(bExactRecipes && BadRefs == 0 && RecipeList.Num() == 14 && RecipeIs(TEXT("flashlight"), TEXT("flashlight"), 1, { {TEXT("glass"), 1}, {TEXT("wire"), 2}, {TEXT("energy_cell"), 1} }),
			FString::Printf(TEXT("Stage 5 crafting: player recipe table exact — plank x6, stick x2, frame, axe 2 stick+3 stone, pickaxe 2 stick+4 stone, mallet 2 stick+4 plank, wood block x6 plank, stone block x12 stone, nail x4, pulse borer 2 stick+2 iron ingot+gear, wide bore +circuit, tunnel cutter 3 iron ingot+2 gear+circuit+motor+servo drive, directional drill 2 metal plate+2 gear+2 circuit+motor+energy cell+composite plate+servo drive, flashlight glass+2 wire+energy cell (%d recipes, %d bad)"), RecipeList.Num(), BadRefs));

		// ---- 4) ingots are refiner products only: no player smelting recipes
		Report(FindRecipe(FName(TEXT("iron_ingot"))) == nullptr && FindRecipe(FName(TEXT("copper_ingot"))) == nullptr,
			TEXT("Stage 5 crafting: iron_ingot / copper_ingot are no longer player-craftable (removed from ExoItems::Recipes; refiner products)"));

		// ---- 5) chain sanity: 1 log -> 6 planks -> 12 sticks; axe needs 2 stick + 3 stone fits within one log + 3 stone
		const FExoCraftRecipe* PlankR = FindRecipe(FName(TEXT("plank")));
		const FExoCraftRecipe* StickR = FindRecipe(FName(TEXT("stick")));
		const bool bChainOk = PlankR && StickR && PlankR->ResultCount == 6 && StickR->Ingredients.Num() == 1
			&& StickR->Ingredients[0].ItemId == FName(TEXT("plank")) && StickR->Ingredients[0].Count == 1
			&& StickR->ResultCount == 2 && (PlankR->ResultCount / StickR->Ingredients[0].Count) * StickR->ResultCount >= 12;
		Report(bChainOk, TEXT("Stage 5 crafting: resource chain is consistent (1 wood_log -> 6 plank -> 12 stick; tool recipes fit early game)"));

		// ---- 6) edible foods: definitions, IsEdible and ApplyFoodEffect (gains + 0..100 clamp)
		const FExoItemDef* Berries = Find(FName(TEXT("berries")));
		const FExoItemDef* Mushroom = Find(FName(TEXT("mushroom")));
		const bool bFoodDefsOk = Berries && Mushroom
			&& Berries->Name == TEXT("Ягоды") && Berries->IconId == FName(TEXT("berries"))
			&& Berries->Category == EExoItemCategory::Misc && FMath::IsNearlyEqual(Berries->MassKg, 0.2f) && Berries->MaxStack == 99
			&& FMath::IsNearlyEqual(Berries->Tint.R, 0.82f, 0.001f) && FMath::IsNearlyEqual(Berries->Tint.G, 0.16f, 0.001f) && FMath::IsNearlyEqual(Berries->Tint.B, 0.24f, 0.001f)
			&& !Berries->Description.IsEmpty() && !Berries->Name.Contains(TEXT("berries"))
			&& Mushroom->Name == TEXT("Грибы") && Mushroom->IconId == FName(TEXT("mushroom"))
			&& Mushroom->Category == EExoItemCategory::Misc && FMath::IsNearlyEqual(Mushroom->MassKg, 0.15f) && Mushroom->MaxStack == 99
			&& FMath::IsNearlyEqual(Mushroom->Tint.R, 0.72f, 0.001f) && FMath::IsNearlyEqual(Mushroom->Tint.G, 0.62f, 0.001f) && FMath::IsNearlyEqual(Mushroom->Tint.B, 0.48f, 0.001f)
			&& !Mushroom->Description.IsEmpty();
		Report(bFoodDefsOk, TEXT("Stage 5 crafting: food items berries (Ягоды/Berries, icon berries, Misc, 0.2 kg, stack 99, red tint) and mushroom (Грибы/Mushrooms, icon mushroom, Misc, 0.15 kg, stack 99) resolve"));

		const bool bEdibleFlags = IsEdible(FName(TEXT("berries"))) && IsEdible(FName(TEXT("mushroom")))
			&& !IsEdible(FName(TEXT("stone"))) && !IsEdible(FName(TEXT("plank"))) && !IsEdible(FName(TEXT("iron_ingot"))) && !IsEdible(NAME_None);
		Report(bEdibleFlags, TEXT("Stage 5 crafting: IsEdible is true for berries/mushroom only and false for materials, tools and empty ids"));

		float BH = 50.0f, BW = 50.0f, BE = 50.0f;
		ApplyFoodEffect(FName(TEXT("berries")), BH, BW, BE);
		const bool bBerriesEffect = FMath::IsNearlyEqual(BH, 52.0f) && FMath::IsNearlyEqual(BW, 62.0f) && FMath::IsNearlyEqual(BE, 58.0f);
		float MH = 50.0f, MW = 50.0f, ME = 50.0f;
		ApplyFoodEffect(FName(TEXT("mushroom")), MH, MW, ME);
		const bool bMushroomEffect = FMath::IsNearlyEqual(MH, 54.0f) && FMath::IsNearlyEqual(MW, 56.0f) && FMath::IsNearlyEqual(ME, 56.0f);
		// Clamp to 100 at the top and leave non-edibles untouched.
		float CH = 99.0f, CW = 95.0f, CE = 97.0f;
		ApplyFoodEffect(FName(TEXT("berries")), CH, CW, CE);
		float NH = 40.0f, NW = 30.0f, NE = 20.0f;
		ApplyFoodEffect(FName(TEXT("stone")), NH, NW, NE);
		float LH = -5.0f, LW = 50.0f, LE = 50.0f;
		ApplyFoodEffect(FName(TEXT("mushroom")), LH, LW, LE);
		const bool bClampOk = FMath::IsNearlyEqual(CH, 100.0f) && FMath::IsNearlyEqual(CW, 100.0f) && FMath::IsNearlyEqual(CE, 100.0f)
			&& FMath::IsNearlyEqual(NH, 40.0f) && FMath::IsNearlyEqual(NW, 30.0f) && FMath::IsNearlyEqual(NE, 20.0f)
			&& FMath::IsNearlyEqual(LH, 0.0f);
		Report(bBerriesEffect && bMushroomEffect && bClampOk,
			TEXT("Stage 5 crafting: ApplyFoodEffect — berries +2 health/+12 water/+8 energy, mushroom +4/+6/+6, clamped 0..100, non-edibles unchanged"));

		// ---- 7) Stage 5.1 drill tool items + recipes (Agent TOOLS)
		struct FDrillItemSpec { const TCHAR* Id; const TCHAR* Icon; int32 Tier; const TCHAR* RuName; };
		const FDrillItemSpec DrillItems[] = {
			{ TEXT("tool_borer"), TEXT("tool_drill_1"), 1, TEXT("Пульсовый бур") },
			{ TEXT("tool_widebore"), TEXT("tool_drill_2"), 2, TEXT("Широкий бур") },
			{ TEXT("tool_tunnel"), TEXT("tool_drill_3"), 3, TEXT("Тоннельный бур") },
			{ TEXT("tool_directional"), TEXT("tool_drill_4"), 4, TEXT("Направленный бур") },
		};
		int32 BadDrillDefs = 0;
		for (const FDrillItemSpec& D : DrillItems)
		{
			const FExoItemDef* Def = Find(FName(D.Id));
			const FExoCraftRecipe* R = FindRecipe(FName(D.Id));
			if (!Def || !R || Def->Category != EExoItemCategory::Tool || Def->MaxStack != 1 || Def->Tier != D.Tier
				|| Def->IconId != FName(D.Icon) || Def->Name != FString(D.RuName) || Def->Description.IsEmpty()
				|| !Def->Description.Contains(TEXT("[ЛКМ]")) || !(Def->MassKg > 0.0f)
				|| R->ResultItemId != Def->Id || R->ResultCount != 1 || R->Category != FString(TEXT("Инструменты"))
				|| R->Description.IsEmpty() || RecipeCategoryLabel(*R).IsEmpty())
			{
				++BadDrillDefs;
			}
		}
		Report(BadDrillDefs == 0, FString::Printf(TEXT("Stage 5.1 crafting: 4 drill tool items (Пульсовый бур / Широкий бур / Тоннельный бур / Направленный бур, icons tool_drill_1..4, Category Tool, stack 1, tiers 1..4) resolve with Tools-category recipes (%d bad)"), BadDrillDefs));

		// ---- 8) item id <-> FExoMiningTools spec mapping (tool_borer->0, tool_widebore->1, tool_tunnel->2, tool_directional->3, tool_pickaxe->4)
		const bool bToolMapOk = FExoMiningTools::NumTools() == 5
			&& FExoMiningTools::PickaxeToolIndex == 4
			&& FExoMiningTools::ToolIndexForItem(FName(TEXT("tool_borer"))) == 0
			&& FExoMiningTools::ToolIndexForItem(FName(TEXT("tool_widebore"))) == 1
			&& FExoMiningTools::ToolIndexForItem(FName(TEXT("tool_tunnel"))) == 2
			&& FExoMiningTools::ToolIndexForItem(FName(TEXT("tool_directional"))) == 3
			&& FExoMiningTools::ToolIndexForItem(FName(TEXT("tool_pickaxe"))) == 4
			&& FExoMiningTools::ToolIndexForItem(FName(TEXT("tool_axe"))) == INDEX_NONE
			&& FExoMiningTools::ToolIndexForItem(FName(TEXT("tool_mallet"))) == INDEX_NONE
			&& FExoMiningTools::ToolIndexForItem(NAME_None) == INDEX_NONE;
		int32 BadToolMap = 0;
		for (int32 i = 0; i < FExoMiningTools::NumTools(); ++i)
		{
			const TCHAR* Id = FExoMiningTools::ItemIdForTool(i);
			if (!Id || !Find(FName(Id)) || FExoMiningTools::ToolIndexForItem(FName(Id)) != i)
			{
				++BadToolMap;
			}
		}
		Report(bToolMapOk && BadToolMap == 0 && FExoMiningTools::ItemIdForTool(-1) == nullptr && FExoMiningTools::ItemIdForTool(5) == nullptr,
			FString::Printf(TEXT("Stage 5.1 tools: 5 mining tool specs with item mapping tool_borer->0, tool_widebore->1, tool_tunnel->2, tool_directional->3, tool_pickaxe->4 (axe/mallet/empty unmapped; %d bad)"), BadToolMap));

		// ---- 9) pickaxe spec (index 4): 110 cm sphere, slower than every drill (1.6x base mining time), valid dig op
		const FExoToolSpec& PickSpec = FExoMiningTools::Get(FExoMiningTools::PickaxeToolIndex);
		const FExoToolSpec& BorerSpec = FExoMiningTools::Get(FExoMiningTools::PulseBorerToolIndex);
		const float StoneBase = FExoMaterialRegistry::Get(EExoMaterial::Stone).Mining.MiningTimeSeconds;
		const float PickStone = FExoMiningTools::ComputeMiningTimeSeconds(EExoMaterial::Stone, FExoMiningTools::PickaxeToolIndex);
		bool bDrillsFaster = StoneBase > 0.0f;
		for (int32 i = 0; i < FExoMiningTools::PickaxeToolIndex; ++i)
		{
			bDrillsFaster &= FExoMiningTools::Get(i).Power > PickSpec.Power
				&& FExoMiningTools::ComputeMiningTimeSeconds(EExoMaterial::Stone, i) < PickStone;
		}
		const FExoDigOp PickOp = FExoMiningTools::MakeDigOp(FExoMiningTools::PickaxeToolIndex, FVector(100.0, 200.0, 300.0), FVector(0.0, 0.0, 1.0), 5, 0);
		FExoDigOp PickClean;
		FString PickErr;
		const bool bPickSan = FExoMiningTools::SanitizeClientDigOp(PickOp, FVector(100.0, 200.0, 360.0), 520.0f, FExoMiningTools::PickaxeToolIndex, PickClean, &PickErr);
		const bool bPickSpecOk = PickSpec.Profile == EExoDigProfile::Sphere && FMath::IsNearlyEqual(PickSpec.RadiusCm, 110.0f)
			&& !PickSpec.Name.IsEmpty() && PickSpec.Power < BorerSpec.Power
			&& FMath::IsNearlyEqual(PickStone, StoneBase * 1.6f, 0.01f) && bDrillsFaster
			&& PickOp.Profile == static_cast<uint8>(EExoDigProfile::Sphere) && FMath::IsNearlyEqual(PickOp.RadiusCm, 110.0f)
			&& bPickSan && FMath::IsNearlyEqual(PickClean.RadiusCm, 110.0f) && PickClean.Profile == static_cast<uint8>(EExoDigProfile::Sphere);
		Report(bPickSpecOk, FString::Printf(TEXT("Stage 5.1 tools: pickaxe spec index 4 — 110 cm sphere, Power %.3f < Pulse Borer %.2f, stone time %.2fs = 1.6x base %.2fs, dig op validates (%s)"),
			PickSpec.Power, BorerSpec.Power, PickStone, StoneBase, *PickErr));
	}
}
