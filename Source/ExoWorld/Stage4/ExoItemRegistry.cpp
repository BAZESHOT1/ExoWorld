// ExoWorld Stage 4 — static item & crafting recipe registry (Agent CORE).
#include "Stage4/ExoItemRegistry.h"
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
		EExoItemCategory Category, float MassKg, int32 MaxStack, const TCHAR* IconId, const FLinearColor& Tint, int32 Tier = 0)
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
		GItemIndexById.Add(Def.Id, GItems.Num());
		GItems.Add(MoveTemp(Def));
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
			TEXT("Очищенное железо для инструментов и крепежа."), TEXT("Refined iron for tools and fasteners."),
			EExoItemCategory::Component, 2.5f, 99, TEXT("ingot"), FLinearColor(0.62f, 0.64f, 0.68f));
		AddItem(TEXT("copper_ingot"), TEXT("Медный слиток"), TEXT("Copper Ingot"),
			TEXT("Ковкая медь для проводки и отделки."), TEXT("Malleable copper for wiring and fittings."),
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

		// ---------------------------------------------------------------- tools
		AddItem(TEXT("tool_axe"), TEXT("Топор"), TEXT("Axe"),
			TEXT("Рубит деревья и кустарник. [ЛКМ] — удар."), TEXT("Chops trees and shrubs. [LMB] to swing."),
			EExoItemCategory::Tool, 2.2f, 1, TEXT("tool_axe"), FLinearColor(0.60f, 0.42f, 0.24f), 1);
		AddItem(TEXT("tool_pickaxe"), TEXT("Кирка"), TEXT("Pickaxe"),
			TEXT("Дробит породу и добывает руду. [ЛКМ] — удар."), TEXT("Breaks rock and mines ore. [LMB] to strike."),
			EExoItemCategory::Tool, 2.6f, 1, TEXT("tool_pickaxe"), ToolSteel, 1);
		AddItem(TEXT("tool_mallet"), TEXT("Киянка"), TEXT("Mallet"),
			TEXT("Возводит каркас и достраивает блоки. [F] — построить."), TEXT("Raises frames and completes blocks. [F] to build."),
			EExoItemCategory::Tool, 1.4f, 1, TEXT("tool_mallet"), FLinearColor(0.68f, 0.52f, 0.34f), 2);
		AddItem(TEXT("water_skin"), TEXT("Фляга с водой"), TEXT("Waterskin"),
			TEXT("Кожаная фляга для воды в долгих походах."), TEXT("Leather waterskin for long expeditions."),
			EExoItemCategory::Misc, 0.6f, 1, TEXT("misc"), FLinearColor(0.30f, 0.50f, 0.70f));

		// ---------------------------------------------------------------- recipes
		const TCHAR* Materials = TEXT("Материалы");
		const TCHAR* Tools = TEXT("Инструменты");

		AddRecipe(TEXT("plank"), Materials,
			TEXT("Распилить бревно на две доски."), TEXT("Saw one log into two planks."),
			TEXT("plank"), 2, { {TEXT("wood_log"), 1} });
		AddRecipe(TEXT("stick"), Materials,
			TEXT("Нащепить палок из доски."), TEXT("Whittle sticks from a plank."),
			TEXT("stick"), 2, { {TEXT("plank"), 1} });
		AddRecipe(TEXT("frame"), Materials,
			TEXT("Собрать каркас из досок и палок."), TEXT("Assemble a frame from planks and sticks."),
			TEXT("frame"), 1, { {TEXT("plank"), 2}, {TEXT("stick"), 2} });
		AddRecipe(TEXT("wood_block_item"), Materials,
			TEXT("Сколотить деревянный строительный блок."), TEXT("Nail together a wooden building block."),
			TEXT("wood_block_item"), 1, { {TEXT("plank"), 4} });
		AddRecipe(TEXT("stone_block_item"), Materials,
			TEXT("Вырубить каменный строительный блок."), TEXT("Cut a stone building block."),
			TEXT("stone_block_item"), 1, { {TEXT("stone"), 4} });
		AddRecipe(TEXT("iron_ingot"), Materials,
			TEXT("Переплавить железную руду в слиток."), TEXT("Smelt iron ore into an ingot."),
			TEXT("iron_ingot"), 1, { {TEXT("iron_ore"), 2} });
		AddRecipe(TEXT("copper_ingot"), Materials,
			TEXT("Переплавить медную руду в слиток."), TEXT("Smelt copper ore into an ingot."),
			TEXT("copper_ingot"), 1, { {TEXT("copper_ore"), 2} });
		AddRecipe(TEXT("nail"), Materials,
			TEXT("Нарезать четыре гвоздя из железного слитка."), TEXT("Cut four nails from an iron ingot."),
			TEXT("nail"), 4, { {TEXT("iron_ingot"), 1} });
		AddRecipe(TEXT("tool_mallet"), Tools,
			TEXT("Простая деревянная киянка для стройки."), TEXT("Simple wooden mallet for building."),
			TEXT("tool_mallet"), 1, { {TEXT("plank"), 2}, {TEXT("stone"), 1} });
		AddRecipe(TEXT("tool_axe"), Tools,
			TEXT("Железный топор для рубки деревьев."), TEXT("Iron axe for chopping trees."),
			TEXT("tool_axe"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2} });
		AddRecipe(TEXT("tool_pickaxe"), Tools,
			TEXT("Железная кирка для добычи породы и руды."), TEXT("Iron pickaxe for mining rock and ore."),
			TEXT("tool_pickaxe"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 3} });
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
}
