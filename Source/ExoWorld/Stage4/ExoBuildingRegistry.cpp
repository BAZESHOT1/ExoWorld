// ExoWorld Stage 4 — static building block registry (Agent CORE).
#include "Stage4/ExoBuildingRegistry.h"
#include "UI/ExoLocalization.h"

#include "HAL/CriticalSection.h"

namespace
{
	FCriticalSection GBuildRegistryLock;
	bool GBuildRegistryInitialized = false;

	TArray<FExoBuildBlockDef> GBlocks;
	TMap<FName, int32> GBlockIndexById;
	// Raw EN strings so DisplayName/Description follow the live UI language (RU is stored in the defs).
	TMap<FName, FString> GBlockNameEn;
	TMap<FName, FString> GBlockDescEn;

	void AddBlock(const TCHAR* Id, const TCHAR* RuName, const TCHAR* EnName, const TCHAR* RuDesc, const TCHAR* EnDesc,
		EExoBuildCategory Category, float SizeCm, const TCHAR* IconId, const FLinearColor& Tint,
		std::initializer_list<TPair<const TCHAR*, int32>> Cost)
	{
		FExoBuildBlockDef Def;
		Def.Id = FName(Id);
		Def.Name = FString(RuName);
		Def.Description = FString(RuDesc);
		GBlockNameEn.Add(Def.Id, FString(EnName));
		GBlockDescEn.Add(Def.Id, FString(EnDesc));
		Def.Category = Category;
		Def.SizeCm = SizeCm;
		Def.IconId = FName(IconId);
		Def.Tint = Tint;
		for (const TPair<const TCHAR*, int32>& Entry : Cost)
		{
			FExoCraftIngredient Ing;
			Ing.ItemId = FName(Entry.Key);
			Ing.Count = FMath::Max(1, Entry.Value);
			Def.Cost.Add(Ing);
		}
		GBlockIndexById.Add(Def.Id, GBlocks.Num());
		GBlocks.Add(MoveTemp(Def));
	}

	void BuildBuildingRegistry()
	{
		const FLinearColor WoodTint(0.55f, 0.38f, 0.22f);
		const FLinearColor StoneTint(0.52f, 0.52f, 0.55f);
		const FLinearColor FrameTint(0.72f, 0.60f, 0.42f);

		// Wood
		AddBlock(TEXT("wood_block"), TEXT("Деревянный блок"), TEXT("Wooden Block"),
			TEXT("Куб 1×1 м из досок. Тёплый и лёгкий материал для стен и полов."),
			TEXT("1×1 m cube built from planks. A warm, light material for walls and floors."),
			EExoBuildCategory::Wood, 100.0f, TEXT("block_wood"), WoodTint, { {TEXT("plank"), 4} });
		AddBlock(TEXT("wood_panel"), TEXT("Деревянная панель"), TEXT("Wooden Panel"),
			TEXT("Полублок 50 см — удобен для ступеней и отделки."),
			TEXT("50 cm half-block — handy for steps and trim."),
			EExoBuildCategory::Wood, 50.0f, TEXT("block_wood"), WoodTint, { {TEXT("plank"), 2} });

		// Stone
		AddBlock(TEXT("stone_block"), TEXT("Каменный блок"), TEXT("Stone Block"),
			TEXT("Куб 1×1 м из камня. Надёжная защита и прочный фундамент."),
			TEXT("1×1 m stone cube. Solid protection and a sturdy foundation."),
			EExoBuildCategory::Stone, 100.0f, TEXT("block_stone"), StoneTint, { {TEXT("stone"), 4} });
		AddBlock(TEXT("stone_brick"), TEXT("Каменный кирпич"), TEXT("Stone Brick"),
			TEXT("Небольшой блок 25 см для точной кладки."),
			TEXT("Small 25 cm block for precise masonry."),
			EExoBuildCategory::Stone, 25.0f, TEXT("block_stone"), StoneTint, { {TEXT("stone"), 1} });

		// Frame
		AddBlock(TEXT("frame_block"), TEXT("Каркасный блок"), TEXT("Frame Block"),
			TEXT("Куб 1×1 м: лёгкий каркас, который достраивается киянкой до полного блока."),
			TEXT("1×1 m cube: a light frame that is completed into a solid block with the mallet."),
			EExoBuildCategory::Frame, 100.0f, TEXT("frame"), FrameTint, { {TEXT("frame"), 2} });
		AddBlock(TEXT("frame_small"), TEXT("Малый каркас"), TEXT("Small Frame"),
			TEXT("Каркас 50 см для лёгких перегородок и навесов."),
			TEXT("50 cm frame for light partitions and canopies."),
			EExoBuildCategory::Frame, 50.0f, TEXT("frame"), FrameTint, { {TEXT("frame"), 1} });
	}
}

namespace ExoBuilding
{
	void EnsureInit()
	{
		if (GBuildRegistryInitialized)
		{
			return;
		}
		FScopeLock Lock(&GBuildRegistryLock);
		if (GBuildRegistryInitialized)
		{
			return;
		}
		GBlocks.Reset();
		GBlockIndexById.Reset();
		GBlockNameEn.Reset();
		GBlockDescEn.Reset();
		BuildBuildingRegistry();
		GBuildRegistryInitialized = true;
	}

	const TArray<FExoBuildBlockDef>& Blocks()
	{
		EnsureInit();
		return GBlocks;
	}

	const FExoBuildBlockDef* Find(FName Id)
	{
		EnsureInit();
		if (Id.IsNone())
		{
			return nullptr;
		}
		const int32* Index = GBlockIndexById.Find(Id);
		return (Index && GBlocks.IsValidIndex(*Index)) ? &GBlocks[*Index] : nullptr;
	}

	FString CategoryLabel(EExoBuildCategory Category)
	{
		switch (Category)
		{
		case EExoBuildCategory::Wood:  return EXOLOC("Деревянные", "Wood");
		case EExoBuildCategory::Stone: return EXOLOC("Каменные", "Stone");
		case EExoBuildCategory::Frame: return EXOLOC("Каркасные", "Frame");
		default:                       return EXOLOC("Прочее", "Misc");
		}
	}

	FString DisplayName(FName BlockId)
	{
		if (const FExoBuildBlockDef* Def = Find(BlockId))
		{
			if (ExoLoc::GetLanguage() == EExoLanguage::English)
			{
				if (const FString* En = GBlockNameEn.Find(BlockId))
				{
					return *En;
				}
			}
			return Def->Name;
		}
		return BlockId.ToString();
	}

	FString Description(FName BlockId)
	{
		if (const FExoBuildBlockDef* Def = Find(BlockId))
		{
			if (ExoLoc::GetLanguage() == EExoLanguage::English)
			{
				if (const FString* En = GBlockDescEn.Find(BlockId))
				{
					return *En;
				}
			}
			return Def->Description;
		}
		return FString();
	}
}
