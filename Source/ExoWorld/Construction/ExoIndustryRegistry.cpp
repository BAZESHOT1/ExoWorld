// ExoWorld Stage 5 — refiner & assembler recipe registry + shared industry/internal helpers (Agent INDUSTRY).
// Data-driven: machine logic (ExoIndustry.cpp), item network (ExoItemNetwork.cpp) and UI all read recipes through this API.

#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoIndustryInternal.h"
#include "Construction/ExoBlockRegistry.h"
#include "Stage4/ExoItemRegistry.h"
#include "UI/ExoLocalization.h"

namespace
{
	struct FExoIndustryData
	{
		TArray<FExoMachineRecipe> Recipes;
		TMap<FName, int32> IndexById;
		TMap<FName, int32> RefinerByInput;
		TArray<int32> AssemblerIndices;
		TMap<FName, TArray<int32>> AssemblerProducing;
		TSet<FName> AssemblerIngredients;
		// Selftest-only block def overrides (empty in production).
		TMap<FName, FExoBlockDef> TestDefs;
	};

	FExoCraftIngredient MakeIngredient(const TCHAR* ItemId, int32 Count)
	{
		FExoCraftIngredient Ing;
		Ing.ItemId = FName(ItemId);
		Ing.Count = Count;
		return Ing;
	}

	FExoIndustryData BuildIndustryData()
	{
		FExoIndustryData D;
		D.Recipes.Reserve(28);

		auto AddRecipe = [&D](const TCHAR* Id, const TCHAR* NameRu, const TCHAR* NameEn, const TCHAR* Machine,
			const TCHAR* InputItem, int32 InputCount, const TCHAR* OutputItem, int32 OutputCount,
			float TimeSeconds, float PowerW, TArray<FExoCraftIngredient> ExtraInputs = TArray<FExoCraftIngredient>())
		{
			FExoMachineRecipe R;
			R.Id = FName(Id);
			R.NameRu = NameRu;
			R.NameEn = NameEn;
			R.Machine = FName(Machine);
			R.InputItem = FName(InputItem);
			R.InputCount = InputCount;
			R.ExtraInputs = MoveTemp(ExtraInputs);
			R.OutputItem = FName(OutputItem);
			R.OutputCount = OutputCount;
			R.TimeSeconds = TimeSeconds;
			R.PowerW = PowerW;
			const int32 Index = D.Recipes.Add(R);
			D.IndexById.Add(R.Id, Index);
		};

		// ------------------------------------------------------------------ refiner: ore -> ingot
		AddRecipe(TEXT("refine_iron"), TEXT("Выплавка железа"), TEXT("Iron Smelting"), TEXT("refiner"),
			TEXT("iron_ore"), 2, TEXT("iron_ingot"), 1, 3.0f, 25.0f);
		AddRecipe(TEXT("refine_copper"), TEXT("Выплавка меди"), TEXT("Copper Smelting"), TEXT("refiner"),
			TEXT("copper_ore"), 2, TEXT("copper_ingot"), 1, 3.0f, 25.0f);
		AddRecipe(TEXT("refine_gold"), TEXT("Выплавка золота"), TEXT("Gold Smelting"), TEXT("refiner"),
			TEXT("gold_ore"), 2, TEXT("gold_ingot"), 1, 4.0f, 30.0f);
		AddRecipe(TEXT("refine_silver"), TEXT("Выплавка серебра"), TEXT("Silver Smelting"), TEXT("refiner"),
			TEXT("silver_ore"), 2, TEXT("silver_ingot"), 1, 4.0f, 30.0f);
		AddRecipe(TEXT("refine_uranium"), TEXT("Выплавка урана"), TEXT("Uranium Smelting"), TEXT("refiner"),
			TEXT("uranium_ore"), 3, TEXT("uranium_ingot"), 1, 5.0f, 35.0f);
		AddRecipe(TEXT("refine_cobalt"), TEXT("Выплавка кобальта"), TEXT("Cobalt Smelting"), TEXT("refiner"),
			TEXT("cobalt_ore"), 3, TEXT("cobalt_ingot"), 1, 5.0f, 35.0f);
		AddRecipe(TEXT("refine_philonite"), TEXT("Выплавка филонита"), TEXT("Philonite Smelting"), TEXT("refiner"),
			TEXT("philonite_ore"), 3, TEXT("philonite_ingot"), 1, 6.0f, 40.0f);
		// Stage 5.8: soil & sand processing chain (dirt -> sand -> silicon); input ids are unique refiner keys.
		AddRecipe(TEXT("refine_soil"), TEXT("Промывка грунта"), TEXT("Soil Washing"), TEXT("refiner"),
			TEXT("soil"), 2, TEXT("sand"), 1, 2.0f, 20.0f);
		AddRecipe(TEXT("refine_silicon"), TEXT("Восстановление кремния"), TEXT("Silicon Reduction"), TEXT("refiner"),
			TEXT("sand"), 2, TEXT("silicon"), 1, 3.0f, 25.0f);

		// ------------------------------------------------------------------ regular assembler: 12 components (10 + 2 silicon-chain)
		AddRecipe(TEXT("asm_gear"), TEXT("Шестерня"), TEXT("Gear"), TEXT("assembler"),
			TEXT("iron_ingot"), 1, TEXT("gear"), 1, 2.0f, 20.0f);
		AddRecipe(TEXT("asm_wire"), TEXT("Провод"), TEXT("Wire"), TEXT("assembler"),
			TEXT("copper_ingot"), 1, TEXT("wire"), 2, 2.0f, 20.0f);
		AddRecipe(TEXT("asm_steel_plate"), TEXT("Металлическая пластина"), TEXT("Metal Plate"), TEXT("assembler"),
			TEXT("iron_ingot"), 2, TEXT("steel_plate"), 1, 3.0f, 25.0f);
		AddRecipe(TEXT("asm_metal_pipe"), TEXT("Металлическая труба"), TEXT("Metal Pipe"), TEXT("assembler"),
			TEXT("steel_plate"), 2, TEXT("metal_pipe"), 1, 3.0f, 25.0f);
		AddRecipe(TEXT("asm_metal_grid"), TEXT("Металлическая решётка"), TEXT("Metal Grating"), TEXT("assembler"),
			TEXT("steel_plate"), 1, TEXT("metal_grid"), 1, 2.0f, 20.0f,
			{ MakeIngredient(TEXT("wire"), 1) });
		AddRecipe(TEXT("asm_copper_coil"), TEXT("Медная катушка"), TEXT("Copper Coil"), TEXT("assembler"),
			TEXT("copper_ingot"), 2, TEXT("copper_coil"), 1, 3.0f, 25.0f,
			{ MakeIngredient(TEXT("wire"), 1) });
		// Stage 5.8: the microchip (circuit) is now built on a silicon die: 1 gold_ingot + 2 wire + 1 silicon.
		AddRecipe(TEXT("asm_circuit"), TEXT("Микросхема"), TEXT("Circuit"), TEXT("assembler"),
			TEXT("gold_ingot"), 1, TEXT("circuit"), 1, 4.0f, 30.0f,
			{ MakeIngredient(TEXT("wire"), 2), MakeIngredient(TEXT("silicon"), 1) });
		AddRecipe(TEXT("asm_bearing"), TEXT("Подшипник"), TEXT("Bearing"), TEXT("assembler"),
			TEXT("steel_plate"), 1, TEXT("bearing"), 1, 3.0f, 25.0f,
			{ MakeIngredient(TEXT("gear"), 1) });
		AddRecipe(TEXT("asm_fasteners"), TEXT("Крепёж"), TEXT("Fasteners"), TEXT("assembler"),
			TEXT("steel_plate"), 1, TEXT("fasteners"), 4, 2.0f, 20.0f);
		AddRecipe(TEXT("asm_motor"), TEXT("Мотор"), TEXT("Motor"), TEXT("assembler"),
			TEXT("gear"), 1, TEXT("motor"), 1, 5.0f, 35.0f,
			{ MakeIngredient(TEXT("copper_coil"), 1), MakeIngredient(TEXT("steel_plate"), 1) });
		// Stage 5.8: silicon -> glass (glass blocks/walls) and silicon photovoltaic cells.
		AddRecipe(TEXT("asm_glass"), TEXT("Стекло"), TEXT("Glass"), TEXT("assembler"),
			TEXT("silicon"), 2, TEXT("glass"), 1, 3.0f, 25.0f);
		AddRecipe(TEXT("asm_solar_cell"), TEXT("Кремниевый фотоэлемент"), TEXT("Photovoltaic Cell"), TEXT("assembler"),
			TEXT("silicon"), 2, TEXT("solar_cell"), 2, 3.0f, 25.0f,
			{ MakeIngredient(TEXT("wire"), 1) });

		// ------------------------------------------------------------------ rare assembler: 7 elite components (advanced assembler only)
		AddRecipe(TEXT("asm_servo_drive"), TEXT("Сервопривод"), TEXT("Servo Drive"), TEXT("assembler_advanced"),
			TEXT("motor"), 1, TEXT("servo_drive"), 1, 8.0f, 50.0f,
			{ MakeIngredient(TEXT("gear"), 1), MakeIngredient(TEXT("circuit"), 1), MakeIngredient(TEXT("wire"), 1) });
		AddRecipe(TEXT("asm_energy_cell"), TEXT("Энергоячейка"), TEXT("Energy Cell"), TEXT("assembler_advanced"),
			TEXT("uranium_ingot"), 1, TEXT("energy_cell"), 1, 10.0f, 55.0f,
			{ MakeIngredient(TEXT("cobalt_ingot"), 1), MakeIngredient(TEXT("circuit"), 1), MakeIngredient(TEXT("wire"), 2) });
		AddRecipe(TEXT("asm_composite_plate"), TEXT("Композитная пластина"), TEXT("Composite Plate"), TEXT("assembler_advanced"),
			TEXT("steel_plate"), 2, TEXT("composite_plate"), 1, 8.0f, 50.0f,
			{ MakeIngredient(TEXT("cobalt_ingot"), 1), MakeIngredient(TEXT("metal_grid"), 1) });
		AddRecipe(TEXT("asm_philonite_core"), TEXT("Филонитовое ядро"), TEXT("Philonite Core"), TEXT("assembler_advanced"),
			TEXT("philonite_ingot"), 1, TEXT("philonite_core"), 1, 12.0f, 65.0f,
			{ MakeIngredient(TEXT("energy_cell"), 1), MakeIngredient(TEXT("circuit"), 1), MakeIngredient(TEXT("wire"), 2) });
		AddRecipe(TEXT("asm_gyro_stabilizer"), TEXT("Гиростабилизатор"), TEXT("Gyro Stabilizer"), TEXT("assembler_advanced"),
			TEXT("motor"), 1, TEXT("gyro_stabilizer"), 1, 10.0f, 60.0f,
			{ MakeIngredient(TEXT("bearing"), 2), MakeIngredient(TEXT("servo_drive"), 1), MakeIngredient(TEXT("circuit"), 1) });
		AddRecipe(TEXT("asm_ion_thruster"), TEXT("Ионный двигатель"), TEXT("Ion Thruster"), TEXT("assembler_advanced"),
			TEXT("philonite_core"), 1, TEXT("ion_thruster"), 1, 14.0f, 75.0f,
			{ MakeIngredient(TEXT("composite_plate"), 1), MakeIngredient(TEXT("servo_drive"), 1), MakeIngredient(TEXT("metal_pipe"), 2), MakeIngredient(TEXT("circuit"), 1) });
		// Stage 5.8: top-tier silicon processor (2 silicon + 1 microchip + 2 wire) — advanced assembler only.
		AddRecipe(TEXT("asm_processor"), TEXT("Процессор"), TEXT("Processor"), TEXT("assembler_advanced"),
			TEXT("silicon"), 2, TEXT("processor"), 1, 8.0f, 50.0f,
			{ MakeIngredient(TEXT("circuit"), 1), MakeIngredient(TEXT("wire"), 2) });

		// ------------------------------------------------------------------ derived lookup tables
		const FName RefinerMachine(TEXT("refiner"));
		const FName AssemblerMachine(TEXT("assembler"));
		const FName AdvancedMachine(TEXT("assembler_advanced"));
		for (int32 i = 0; i < D.Recipes.Num(); ++i)
		{
			const FExoMachineRecipe& R = D.Recipes[i];
			if (R.Machine == RefinerMachine)
			{
				D.RefinerByInput.Add(R.InputItem, i);
			}
			else if (R.Machine == AssemblerMachine || R.Machine == AdvancedMachine)
			{
				D.AssemblerIndices.Add(i);
				D.AssemblerProducing.FindOrAdd(R.OutputItem).Add(i);
				TArray<FExoCraftIngredient> Ings;
				ExoIndustry::GetRecipeIngredients(R, Ings);
				for (const FExoCraftIngredient& Ing : Ings)
				{
					if (!Ing.ItemId.IsNone() && Ing.Count > 0)
					{
						D.AssemblerIngredients.Add(Ing.ItemId);
					}
				}
			}
		}
		return D;
	}

	FExoIndustryData& Data()
	{
		static FExoIndustryData D = BuildIndustryData();
		return D;
	}
}

// ------------------------------------------------------------------------------------------------ public recipe API
namespace ExoIndustry
{
	void EnsureInit()
	{
		(void)Data();
	}

	const TArray<FExoMachineRecipe>& Recipes()
	{
		return Data().Recipes;
	}

	const FExoMachineRecipe* FindRecipe(FName Id)
	{
		const FExoIndustryData& D = Data();
		const int32* Index = D.IndexById.Find(Id);
		return Index ? &D.Recipes[*Index] : nullptr;
	}

	const FExoMachineRecipe* FindRefinerRecipe(FName InputItemId)
	{
		const FExoIndustryData& D = Data();
		const int32* Index = D.RefinerByInput.Find(InputItemId);
		return Index ? &D.Recipes[*Index] : nullptr;
	}

	TArray<const FExoMachineRecipe*> AssemblerRecipes()
	{
		const FExoIndustryData& D = Data();
		TArray<const FExoMachineRecipe*> Out;
		Out.Reserve(D.AssemblerIndices.Num());
		for (const int32 Index : D.AssemblerIndices)
		{
			Out.Add(&D.Recipes[Index]);
		}
		return Out;
	}

	TArray<const FExoMachineRecipe*> RecipesProducing(FName OutputItemId)
	{
		const FExoIndustryData& D = Data();
		TArray<const FExoMachineRecipe*> Out;
		if (const TArray<int32>* Indices = D.AssemblerProducing.Find(OutputItemId))
		{
			Out.Reserve(Indices->Num());
			for (const int32 Index : *Indices)
			{
				Out.Add(&D.Recipes[Index]);
			}
		}
		return Out;
	}

	FString RecipeName(const FExoMachineRecipe& Recipe)
	{
		return ExoLoc::Tr(*Recipe.NameRu, *Recipe.NameEn);
	}

	FString RecipeNameById(FName RecipeId)
	{
		const FExoMachineRecipe* R = FindRecipe(RecipeId);
		return R ? RecipeName(*R) : FString();
	}

	void GetRecipeIngredients(const FExoMachineRecipe& Recipe, TArray<FExoCraftIngredient>& OutIngredients)
	{
		OutIngredients.Reset();
		auto Append = [&OutIngredients](FName ItemId, int32 Count)
		{
			if (ItemId.IsNone() || Count <= 0)
			{
				return;
			}
			for (FExoCraftIngredient& Existing : OutIngredients)
			{
				if (Existing.ItemId == ItemId)
				{
					Existing.Count += Count;
					return;
				}
			}
			FExoCraftIngredient Ing;
			Ing.ItemId = ItemId;
			Ing.Count = Count;
			OutIngredients.Add(Ing);
		};
		Append(Recipe.InputItem, Recipe.InputCount);
		for (const FExoCraftIngredient& Extra : Recipe.ExtraInputs)
		{
			Append(Extra.ItemId, Extra.Count);
		}
	}

	bool IsRefinerRecipe(const FExoMachineRecipe& Recipe)
	{
		return Recipe.Machine == FName(TEXT("refiner"));
	}

	bool IsAssemblerRecipe(const FExoMachineRecipe& Recipe)
	{
		return Recipe.Machine == FName(TEXT("assembler")) || Recipe.Machine == FName(TEXT("assembler_advanced"));
	}

	bool IsAdvancedRecipe(const FExoMachineRecipe& Recipe)
	{
		return Recipe.Machine == FName(TEXT("assembler_advanced"));
	}

	bool RecipeAllowedForBlock(const FExoBlockDef& MachineDef, const FExoMachineRecipe& R)
	{
		switch (MachineDef.Family)
		{
		case EExoBlockFamily::Refiner:           return IsRefinerRecipe(R);
		case EExoBlockFamily::Assembler:         return R.Machine == FName(TEXT("assembler"));
		case EExoBlockFamily::AssemblerAdvanced: return IsAssemblerRecipe(R);
		default:                                 return false;
		}
	}

	TArray<const FExoMachineRecipe*> RecipesForBlock(const FExoBlockDef& MachineDef)
	{
		TArray<const FExoMachineRecipe*> Out;
		if (MachineDef.Family != EExoBlockFamily::Refiner
			&& MachineDef.Family != EExoBlockFamily::Assembler
			&& MachineDef.Family != EExoBlockFamily::AssemblerAdvanced)
		{
			return Out;
		}
		const FExoIndustryData& D = Data();
		for (const FExoMachineRecipe& R : D.Recipes)
		{
			if (RecipeAllowedForBlock(MachineDef, R))
			{
				Out.Add(&R);
			}
		}
		return Out;
	}

	bool IsRefinerInput(FName ItemId)
	{
		return Data().RefinerByInput.Contains(ItemId);
	}

	bool IsAssemblerIngredient(FName ItemId)
	{
		return Data().AssemblerIngredients.Contains(ItemId);
	}
}

// ------------------------------------------------------------------------------------------------ internal helpers
namespace ExoIndustryInternal
{
	const FExoBlockDef* FindBlockDef(FName DefId)
	{
		FExoIndustryData& D = Data();
		if (D.TestDefs.Num() > 0)
		{
			if (const FExoBlockDef* Override = D.TestDefs.Find(DefId))
			{
				return Override;
			}
		}
		return ExoBlocks::Find(DefId);
	}

	void SetTestBlockDef(const FExoBlockDef& Def)
	{
		Data().TestDefs.Add(Def.Id, Def);
	}

	void ClearTestBlockDefs()
	{
		Data().TestDefs.Reset();
	}

	FIntVector GetBlockSize(const FExoBlockDef& Def, int32 GridKind)
	{
		const FIntVector& S = (GridKind == 0) ? Def.SizeCellsBig : Def.SizeCellsSmall;
		return FIntVector(FMath::Max(1, S.X), FMath::Max(1, S.Y), FMath::Max(1, S.Z));
	}

	bool IsRefinerDef(const FExoBlockDef& Def)
	{
		return Def.Family == EExoBlockFamily::Refiner;
	}

	bool IsAssemblerDef(const FExoBlockDef& Def)
	{
		return Def.Family == EExoBlockFamily::Assembler || Def.Family == EExoBlockFamily::AssemblerAdvanced;
	}

	bool IsMachineDef(const FExoBlockDef& Def)
	{
		return IsRefinerDef(Def) || IsAssemblerDef(Def);
	}

	bool MachineAcceptsIngredient(const FExoBlockDef& Def, FName ItemId)
	{
		if (ItemId.IsNone())
		{
			return false;
		}
		if (IsRefinerDef(Def))
		{
			return ExoIndustry::FindRefinerRecipe(ItemId) != nullptr;
		}
		if (IsAssemblerDef(Def))
		{
			TArray<FExoCraftIngredient> Ings;
			for (const FExoMachineRecipe* R : ExoIndustry::RecipesForBlock(Def))
			{
				ExoIndustry::GetRecipeIngredients(*R, Ings);
				for (const FExoCraftIngredient& Ing : Ings)
				{
					if (Ing.ItemId == ItemId && Ing.Count > 0)
					{
						return true;
					}
				}
			}
			return false;
		}
		return false;
	}

	bool IsContainerDef(const FExoBlockDef& Def)
	{
		return Def.bStoresItems && !Def.bIsPipe && !IsMachineDef(Def);
	}

	bool IsPipeDef(const FExoBlockDef& Def)
	{
		return Def.bIsPipe;
	}

	bool IsItemBlockDef(const FExoBlockDef& Def)
	{
		return Def.bStoresItems || Def.bIsPipe;
	}

	int32 GetMaxStack(FName ItemId)
	{
		if (const FExoItemDef* Def = ExoItems::Find(ItemId))
		{
			return FMath::Max(1, Def->MaxStack);
		}
		return 99;
	}

	void EnsureSlots(TArray<FExoItemStack>& Slots, int32 MinSlots)
	{
		if (Slots.Num() < MinSlots)
		{
			Slots.SetNum(MinSlots);
		}
		for (FExoItemStack& Stack : Slots)
		{
			if (Stack.Count <= 0)
			{
				Stack.Count = 0;
				Stack.ItemId = NAME_None;
			}
		}
	}

	int32 CountItem(const TArray<FExoItemStack>& Slots, FName ItemId)
	{
		if (ItemId.IsNone())
		{
			return 0;
		}
		int32 Total = 0;
		for (const FExoItemStack& Stack : Slots)
		{
			if (Stack.Count > 0 && Stack.ItemId == ItemId)
			{
				Total += Stack.Count;
			}
		}
		return Total;
	}

	int32 CountAllItems(const TArray<FExoItemStack>& Slots)
	{
		int32 Total = 0;
		for (const FExoItemStack& Stack : Slots)
		{
			if (Stack.Count > 0 && !Stack.ItemId.IsNone())
			{
				Total += Stack.Count;
			}
		}
		return Total;
	}

	int32 CapacityForItem(const TArray<FExoItemStack>& Slots, FName ItemId)
	{
		if (ItemId.IsNone())
		{
			return 0;
		}
		const int32 MaxStack = GetMaxStack(ItemId);
		int32 Capacity = 0;
		for (const FExoItemStack& Stack : Slots)
		{
			if (Stack.Count <= 0 || Stack.ItemId.IsNone())
			{
				Capacity += MaxStack;
			}
			else if (Stack.ItemId == ItemId)
			{
				Capacity += FMath::Max(0, MaxStack - Stack.Count);
			}
		}
		return Capacity;
	}

	int32 CountEmptySlots(const TArray<FExoItemStack>& Slots)
	{
		int32 Empty = 0;
		for (const FExoItemStack& Stack : Slots)
		{
			if (Stack.Count <= 0 || Stack.ItemId.IsNone())
			{
				++Empty;
			}
		}
		return Empty;
	}

	int32 AddItem(TArray<FExoItemStack>& Slots, FName ItemId, int32 Count)
	{
		if (ItemId.IsNone() || Count <= 0)
		{
			return 0;
		}
		const int32 MaxStack = GetMaxStack(ItemId);
		int32 Remaining = Count;
		// 1) top up existing stacks of the same item
		for (FExoItemStack& Stack : Slots)
		{
			if (Remaining <= 0)
			{
				break;
			}
			if (Stack.ItemId == ItemId && Stack.Count > 0 && Stack.Count < MaxStack)
			{
				const int32 Put = FMath::Min(Remaining, MaxStack - Stack.Count);
				Stack.Count += Put;
				Remaining -= Put;
			}
		}
		// 2) fill empty slots
		for (FExoItemStack& Stack : Slots)
		{
			if (Remaining <= 0)
			{
				break;
			}
			if (Stack.Count <= 0 || Stack.ItemId.IsNone())
			{
				const int32 Put = FMath::Min(Remaining, MaxStack);
				Stack.ItemId = ItemId;
				Stack.Count = Put;
				Remaining -= Put;
			}
		}
		return Count - Remaining;
	}

	bool CanAddItem(const TArray<FExoItemStack>& Slots, FName ItemId, int32 Count)
	{
		if (Count <= 0)
		{
			return true;
		}
		return CapacityForItem(Slots, ItemId) >= Count;
	}

	int32 ConsumeItem(TArray<FExoItemStack>& Slots, FName ItemId, int32 Count)
	{
		if (ItemId.IsNone() || Count <= 0)
		{
			return 0;
		}
		int32 Remaining = Count;
		for (FExoItemStack& Stack : Slots)
		{
			if (Remaining <= 0)
			{
				break;
			}
			if (Stack.Count > 0 && Stack.ItemId == ItemId)
			{
				const int32 Take = FMath::Min(Remaining, Stack.Count);
				Stack.Count -= Take;
				Remaining -= Take;
				if (Stack.Count <= 0)
				{
					Stack.Count = 0;
					Stack.ItemId = NAME_None;
				}
			}
		}
		return Count - Remaining;
	}
}
