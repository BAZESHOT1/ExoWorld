// ExoWorld Stage 5 — refiner / assembler machine simulation (pure logic on FExoStructure; server authoritative).
// Agent INDUSTRY. Called at ~10 Hz by UExoConstructionSubsystem AFTER ExoPower::TickStructure and BEFORE ExoItemNetwork::TickStructure.

#include "Construction/ExoIndustry.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoIndustryInternal.h"
#include "Construction/ExoBlockRegistry.h"
#include "Stage4/ExoItemRegistry.h"
#include "UI/ExoLocalization.h"

namespace
{
	using namespace ExoIndustryInternal;

	FORCEINLINE float SanitizeDt(float Dt)
	{
		return (FMath::IsFinite(Dt) && Dt > 0.0f) ? Dt : 0.0f;
	}

	void ResetCycle(FExoBlockInstance& Block)
	{
		Block.CurrentRecipe = NAME_None;
		Block.ProgressSeconds = 0.0f;
		Block.ProgressTotal = 0.0f;
	}

	void SetIdleState(FExoBlockInstance& Block, EExoMachineState State)
	{
		Block.MachineState = State;
		Block.bRequestPower = false;
		Block.RequestedPowerW = 0.0f;
	}

	void SetWorkingState(FExoBlockInstance& Block, float PowerW, float TimeSeconds)
	{
		Block.bRequestPower = true;
		Block.RequestedPowerW = PowerW;
		Block.ProgressTotal = TimeSeconds;
	}

	// ------------------------------------------------------------------------------------------ refiner
	// Refiner model:
	//  - InputItems hold raw ore. One recipe cycle consumes InputCount ore at COMPLETION (items stay visible in the input
	//    while the progress bar runs; the recipe is dropped + progress reset if the ore disappears mid-cycle).
	//  - Recipe selection: the active refiner recipe is kept while its InputItem still has >= InputCount in InputItems;
	//    when empty the first recipe (scanning InputItems in slot order) with a full batch available is chosen.
	//  - Output must have room for the full OutputCount before any power is requested; otherwise OutputFull (progress paused).
	//  - bRequestPower is set whenever the machine wants to run; bPowered comes from the previous power tick.
	void TickRefiner(FExoBlockInstance& Block, const FExoBlockDef& Def, float Dt)
	{
		EnsureSlots(Block.InputItems, Def.InputSlots);
		EnsureSlots(Block.OutputItems, Def.OutputSlots);

		if (!Block.IsComplete() || !Block.bEnabled)
		{
			SetIdleState(Block, EExoMachineState::Off);
			return; // progress / recipe stay paused for resume
		}

		// 1) Active recipe validation / selection.
		const FExoMachineRecipe* Recipe = nullptr;
		if (!Block.CurrentRecipe.IsNone())
		{
			Recipe = ExoIndustry::FindRecipe(Block.CurrentRecipe);
			if (!Recipe || !ExoIndustry::IsRefinerRecipe(*Recipe) || CountItem(Block.InputItems, Recipe->InputItem) < Recipe->InputCount)
			{
				ResetCycle(Block);
				Recipe = nullptr;
			}
		}
		if (!Recipe)
		{
			for (const FExoItemStack& Stack : Block.InputItems)
			{
				if (Stack.Count <= 0 || Stack.ItemId.IsNone())
				{
					continue;
				}
				const FExoMachineRecipe* Candidate = ExoIndustry::FindRefinerRecipe(Stack.ItemId);
				if (Candidate && CountItem(Block.InputItems, Candidate->InputItem) >= Candidate->InputCount)
				{
					Recipe = Candidate;
					Block.CurrentRecipe = Recipe->Id;
					Block.ProgressSeconds = 0.0f;
					Block.ProgressTotal = Recipe->TimeSeconds;
					break;
				}
			}
		}
		if (!Recipe)
		{
			SetIdleState(Block, EExoMachineState::NoInput);
			Block.ProgressSeconds = 0.0f;
			Block.ProgressTotal = 0.0f;
			return;
		}

		// 2) Output room (full batch must fit before spending power).
		if (!CanAddItem(Block.OutputItems, Recipe->OutputItem, Recipe->OutputCount))
		{
			SetIdleState(Block, EExoMachineState::OutputFull);
			Block.ProgressTotal = Recipe->TimeSeconds;
			return;
		}

		// 3) Want to work.
		SetWorkingState(Block, Recipe->PowerW, Recipe->TimeSeconds);
		if (!Block.bPowered)
		{
			Block.MachineState = EExoMachineState::NoPower;
			return;
		}

		Block.MachineState = EExoMachineState::Working;
		Block.ProgressSeconds = FMath::Min(Block.ProgressSeconds, Block.ProgressTotal) + Dt;
		if (Block.ProgressSeconds + KINDA_SMALL_NUMBER < Block.ProgressTotal)
		{
			return;
		}

		// 4) Complete cycle: consume ore + produce ingot atomically.
		const bool bInputOk = CountItem(Block.InputItems, Recipe->InputItem) >= Recipe->InputCount;
		const bool bOutputOk = CanAddItem(Block.OutputItems, Recipe->OutputItem, Recipe->OutputCount);
		if (!bInputOk || !bOutputOk)
		{
			// Input removed mid-cycle or output filled meanwhile: drop the cycle (no item is created or lost).
			ResetCycle(Block);
			SetIdleState(Block, bOutputOk ? EExoMachineState::NoInput : EExoMachineState::OutputFull);
			return;
		}
		ConsumeItem(Block.InputItems, Recipe->InputItem, Recipe->InputCount);
		AddItem(Block.OutputItems, Recipe->OutputItem, Recipe->OutputCount);
		ResetCycle(Block);
		// Re-evaluation (next recipe / idle) happens on the next tick; state remains Working for this tick.
		Block.MachineState = EExoMachineState::Working;
	}

	// ------------------------------------------------------------------------------------------ assembler
	bool HasAllIngredients(const TArray<FExoItemStack>& Inputs, const TArray<FExoCraftIngredient>& Ingredients)
	{
		for (const FExoCraftIngredient& Ing : Ingredients)
		{
			if (!Ing.ItemId.IsNone() && Ing.Count > 0 && CountItem(Inputs, Ing.ItemId) < Ing.Count)
			{
				return false;
			}
		}
		return true;
	}

	void ConsumeAllIngredients(TArray<FExoItemStack>& Inputs, const TArray<FExoCraftIngredient>& Ingredients)
	{
		for (const FExoCraftIngredient& Ing : Ingredients)
		{
			if (!Ing.ItemId.IsNone() && Ing.Count > 0)
			{
				ConsumeItem(Inputs, Ing.ItemId, Ing.Count);
			}
		}
	}

	// Assembler model:
	//  - Queue[0] is the highest priority entry. Empty / invalid entries are pruned.
	//  - At cycle start ALL ingredients are consumed from InputItems and reserved for the product; CurrentRecipe = front id.
	//    If ingredients are missing the cycle does not start: NoInput, nothing consumed, no power requested.
	//  - While a cycle is active its product must fit into OutputItems (OutputFull pauses progress; the reserved ingredients
	//    stay consumed). On completion the product is added and Queue[0].Count is decremented (entry removed at 0).
	void TickAssembler(FExoBlockInstance& Block, const FExoBlockDef& Def, float Dt)
	{
		EnsureSlots(Block.InputItems, Def.InputSlots);
		EnsureSlots(Block.OutputItems, Def.OutputSlots);

		if (!Block.IsComplete() || !Block.bEnabled)
		{
			SetIdleState(Block, EExoMachineState::Off);
			return; // queue + active cycle stay paused for resume
		}

		// Prune invalid front entries: unknown ids / recipes not allowed for this machine (regular assembler rejects rare recipes).
		while (Block.Queue.Num() > 0)
		{
			const FExoQueueItem& Front = Block.Queue[0];
			if (Front.Count <= 0)
			{
				Block.Queue.RemoveAt(0);
				continue;
			}
			const FExoMachineRecipe* FrontRecipe = ExoIndustry::FindRecipe(Front.RecipeId);
			if (!FrontRecipe || !ExoIndustry::RecipeAllowedForBlock(Def, *FrontRecipe))
			{
				Block.Queue.RemoveAt(0);
				Block.CurrentRecipe = NAME_None;
				Block.ProgressSeconds = 0.0f;
				Block.ProgressTotal = 0.0f;
				continue;
			}
			break;
		}

		// Drop zero/negative count entries anywhere in the queue (defensive).
		for (int32 i = Block.Queue.Num() - 1; i >= 0; --i)
		{
			if (Block.Queue[i].Count <= 0)
			{
				Block.Queue.RemoveAt(i);
			}
		}

		if (Block.Queue.Num() == 0)
		{
			ResetCycle(Block);
			SetIdleState(Block, EExoMachineState::Idle);
			return;
		}

		const FExoMachineRecipe* Recipe = ExoIndustry::FindRecipe(Block.Queue[0].RecipeId);
		if (!Recipe || !ExoIndustry::RecipeAllowedForBlock(Def, *Recipe))
		{
			// Defensive: validated above.
			ResetCycle(Block);
			SetIdleState(Block, EExoMachineState::Idle);
			return;
		}

		TArray<FExoCraftIngredient> Ingredients;
		ExoIndustry::GetRecipeIngredients(*Recipe, Ingredients);

		// 1) Start a new cycle when the active recipe differs from the queue front.
		if (Block.CurrentRecipe != Recipe->Id)
		{
			Block.ProgressSeconds = 0.0f;
			Block.ProgressTotal = Recipe->TimeSeconds;
			if (!HasAllIngredients(Block.InputItems, Ingredients))
			{
				Block.CurrentRecipe = NAME_None;
				Block.ProgressSeconds = 0.0f;
				SetIdleState(Block, EExoMachineState::NoInput);
				return;
			}
			// Reserve ingredients for this cycle.
			ConsumeAllIngredients(Block.InputItems, Ingredients);
			Block.CurrentRecipe = Recipe->Id;
			Block.ProgressSeconds = 0.0f;
			Block.ProgressTotal = Recipe->TimeSeconds;
		}
		else if (Block.ProgressTotal <= 0.0f)
		{
			Block.ProgressTotal = Recipe->TimeSeconds;
		}

		// 2) Output room check (reserved ingredients stay consumed while waiting).
		if (!CanAddItem(Block.OutputItems, Recipe->OutputItem, Recipe->OutputCount))
		{
			SetIdleState(Block, EExoMachineState::OutputFull);
			if (Block.ProgressSeconds > Block.ProgressTotal)
			{
				Block.ProgressSeconds = Block.ProgressTotal;
			}
			return;
		}

		// 3) Want to work.
		SetWorkingState(Block, Recipe->PowerW, Recipe->TimeSeconds);
		if (!Block.bPowered)
		{
			Block.MachineState = EExoMachineState::NoPower;
			return;
		}

		Block.MachineState = EExoMachineState::Working;
		Block.ProgressSeconds += Dt;
		if (Block.ProgressSeconds + KINDA_SMALL_NUMBER < Block.ProgressTotal)
		{
			return;
		}

		// 4) Complete cycle: product -> output, decrement the queue front.
		if (!CanAddItem(Block.OutputItems, Recipe->OutputItem, Recipe->OutputCount))
		{
			// Output filled up meanwhile: wait at 100% without losing the reserved ingredients.
			Block.ProgressSeconds = Block.ProgressTotal;
			SetIdleState(Block, EExoMachineState::OutputFull);
			return;
		}
		AddItem(Block.OutputItems, Recipe->OutputItem, Recipe->OutputCount);
		Block.Queue[0].Count -= 1;
		if (Block.Queue[0].Count <= 0)
		{
			Block.Queue.RemoveAt(0);
		}
		ResetCycle(Block);
		Block.MachineState = EExoMachineState::Working;
	}
}

// ------------------------------------------------------------------------------------------------ public tick
namespace ExoIndustrySim
{
	void TickStructure(FExoStructure& S, float Dt)
	{
		const float Step = SanitizeDt(Dt);
		for (FExoBlockInstance& Block : S.Blocks)
		{
			const FExoBlockDef* Def = ExoIndustryInternal::FindBlockDef(Block.DefId);
			if (!Def)
			{
				continue;
			}
			if (Def->Family == EExoBlockFamily::Refiner)
			{
				TickRefiner(Block, *Def, Step);
			}
			else if (Def->Family == EExoBlockFamily::Assembler || Def->Family == EExoBlockFamily::AssemblerAdvanced)
			{
				TickAssembler(Block, *Def, Step);
			}
		}
	}
}

// ------------------------------------------------------------------------------------------------ self-tests
namespace
{
	const TCHAR* const TestRefinerId = TEXT("utest_refiner");
	const TCHAR* const TestAssemblerId = TEXT("utest_assembler");
	const TCHAR* const TestAdvancedId = TEXT("utest_assembler_advanced");

	struct FIndustryTestScope
	{
		TArray<FString>& Pass;
		TArray<FString>& Fail;
		int32 Count = 0;

		FIndustryTestScope(TArray<FString>& InPass, TArray<FString>& InFail) : Pass(InPass), Fail(InFail)
		{
			ExoIndustryInternal::ClearTestBlockDefs();
		}
		~FIndustryTestScope()
		{
			ExoIndustryInternal::ClearTestBlockDefs();
		}
		void Check(bool bCondition, const TCHAR* Name)
		{
			++Count;
			FString Line = FString::Printf(TEXT("Industry: %s"), Name);
			if (bCondition)
			{
				Pass.Add(Line);
			}
			else
			{
				Fail.Add(Line);
			}
		}
	};

	FExoBlockDef MakeIndustryTestDef(const TCHAR* Id, EExoBlockFamily Family, int32 InputSlots, int32 OutputSlots, float PowerUseW = 60.0f)
	{
		FExoBlockDef D;
		D.Id = FName(Id);
		D.NameRu = Id;
		D.NameEn = Id;
		D.Family = Family;
		D.Category = EExoBlockCategory::Production;
		D.SizeCellsBig = FIntVector(1, 1, 1);
		D.SizeCellsSmall = FIntVector(1, 1, 1);
		D.bFunctional = true;
		D.bConductive = true;
		D.bConsumesPower = true;
		D.bStoresItems = true;
		D.InputSlots = InputSlots;
		D.OutputSlots = OutputSlots;
		D.PowerUseW = PowerUseW;
		return D;
	}

	int32 AddMachineBlock(FExoStructure& S, const TCHAR* DefId, int32 Progress = 100, bool bEnabled = true)
	{
		FExoBlockInstance B;
		B.Index = S.Blocks.Num();
		B.DefId = FName(DefId);
		B.Progress = (uint8)FMath::Clamp(Progress, 0, 100);
		B.bEnabled = bEnabled;
		if (const FExoBlockDef* Def = ExoIndustryInternal::FindBlockDef(B.DefId))
		{
			B.InputItems.SetNum(Def->InputSlots);
			B.OutputItems.SetNum(Def->OutputSlots);
		}
		S.Blocks.Add(B);
		return B.Index;
	}

	void PutInput(FExoStructure& S, int32 BlockIdx, int32 Slot, FName Item, int32 Count)
	{
		TArray<FExoItemStack>& Arr = S.Blocks[BlockIdx].InputItems;
		if (Arr.Num() <= Slot)
		{
			Arr.SetNum(Slot + 1);
		}
		Arr[Slot].ItemId = Item;
		Arr[Slot].Count = Count;
	}

	void PutOutput(FExoStructure& S, int32 BlockIdx, int32 Slot, FName Item, int32 Count)
	{
		TArray<FExoItemStack>& Arr = S.Blocks[BlockIdx].OutputItems;
		if (Arr.Num() <= Slot)
		{
			Arr.SetNum(Slot + 1);
		}
		Arr[Slot].ItemId = Item;
		Arr[Slot].Count = Count;
	}

	void AddQueue(FExoStructure& S, int32 BlockIdx, const TCHAR* RecipeId, int32 Count)
	{
		FExoQueueItem Q;
		Q.RecipeId = FName(RecipeId);
		Q.Count = Count;
		S.Blocks[BlockIdx].Queue.Add(Q);
	}

	/** Tick with the manual power flag applied to every block first. */
	void TickWithPower(FExoStructure& S, float Dt, bool bPowered)
	{
		for (FExoBlockInstance& B : S.Blocks)
		{
			B.bPowered = bPowered;
		}
		ExoIndustrySim::TickStructure(S, Dt);
	}

	void RunTicks(FExoStructure& S, int32 Ticks, float Dt, bool bPowered)
	{
		for (int32 i = 0; i < Ticks; ++i)
		{
			TickWithPower(S, Dt, bPowered);
		}
	}

	int32 OutCount(const FExoStructure& S, int32 BlockIdx, FName Item)
	{
		return ExoIndustryInternal::CountItem(S.Blocks[BlockIdx].OutputItems, Item);
	}

	int32 InCount(const FExoStructure& S, int32 BlockIdx, FName Item)
	{
		return ExoIndustryInternal::CountItem(S.Blocks[BlockIdx].InputItems, Item);
	}
}

namespace ExoIndustrySim
{
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		FIndustryTestScope T(OutPass, OutFail);
		ExoIndustry::EnsureInit();

		// Test block defs with known slot counts (independent from the BLOCKS registry content).
		ExoIndustryInternal::SetTestBlockDef(MakeIndustryTestDef(TestRefinerId, EExoBlockFamily::Refiner, 6, 4, 40.0f));
		ExoIndustryInternal::SetTestBlockDef(MakeIndustryTestDef(TestAssemblerId, EExoBlockFamily::Assembler, 8, 4, 60.0f));
		ExoIndustryInternal::SetTestBlockDef(MakeIndustryTestDef(TestAdvancedId, EExoBlockFamily::AssemblerAdvanced, 12, 6, 120.0f));
		FExoBlockDef NonMachineDef = MakeIndustryTestDef(TEXT("utest_not_machine"), EExoBlockFamily::Container, 0, 0, 0.0f);
		NonMachineDef.bConsumesPower = false;
		NonMachineDef.bStoresItems = true;
		ExoIndustryInternal::SetTestBlockDef(NonMachineDef);

		// ============================================================== registry
		{
			const TArray<FExoMachineRecipe>& All = ExoIndustry::Recipes();
			int32 Refiners = 0, RegularAsm = 0, RareAsm = 0;
			bool bIdsUnique = true, bItemsValid = true, bFindOk = true, bRefinerLookupOk = true;
			TSet<FName> SeenIds;
			for (const FExoMachineRecipe& R : All)
			{
				if (SeenIds.Contains(R.Id)) bIdsUnique = false;
				SeenIds.Add(R.Id);
				if (ExoIndustry::IsRefinerRecipe(R))
				{
					++Refiners;
					if (ExoIndustry::FindRefinerRecipe(R.InputItem) != &R) bRefinerLookupOk = false;
				}
				else if (ExoIndustry::IsAssemblerRecipe(R))
				{
					if (ExoIndustry::IsAdvancedRecipe(R))
					{
						++RareAsm;
						if (R.Machine != FName(TEXT("assembler_advanced"))) bItemsValid = false;
					}
					else
					{
						++RegularAsm;
						if (R.Machine != FName(TEXT("assembler"))) bItemsValid = false;
					}
				}
				if (ExoIndustry::FindRecipe(R.Id) != &R) bFindOk = false;
				TArray<FExoCraftIngredient> Ings;
				ExoIndustry::GetRecipeIngredients(R, Ings);
				if (Ings.Num() == 0 || R.OutputItem.IsNone() || R.OutputCount <= 0 || R.TimeSeconds <= 0.0f || R.PowerW <= 0.0f)
				{
					bItemsValid = false;
				}
				for (const FExoCraftIngredient& Ing : Ings)
				{
					if (ExoItems::Find(Ing.ItemId) == nullptr || Ing.Count <= 0) bItemsValid = false;
				}
				if (ExoItems::Find(R.OutputItem) == nullptr) bItemsValid = false;
			}
			T.Check(All.Num() == 28 && Refiners == 9 && RegularAsm == 12 && RareAsm == 7 && bIdsUnique,
				TEXT("recipe registry: 28 recipes (9 refiner + 12 regular assembler + 7 rare assembler_advanced), unique ids"));
			T.Check(bItemsValid && bFindOk && bRefinerLookupOk, TEXT("recipe registry: items resolve, FindRecipe / FindRefinerRecipe consistent, Machine fields match recipe class"));
			T.Check(ExoIndustry::FindRefinerRecipe(TEXT("iron_ore")) == ExoIndustry::FindRecipe(TEXT("refine_iron"))
				&& ExoIndustry::FindRefinerRecipe(TEXT("philonite_ore")) == ExoIndustry::FindRecipe(TEXT("refine_philonite"))
				&& ExoIndustry::FindRefinerRecipe(TEXT("soil")) == ExoIndustry::FindRecipe(TEXT("refine_soil"))
				&& ExoIndustry::FindRefinerRecipe(TEXT("sand")) == ExoIndustry::FindRecipe(TEXT("refine_silicon"))
				&& ExoIndustry::FindRefinerRecipe(TEXT("iron_ingot")) == nullptr
				&& ExoIndustry::FindRefinerRecipe(TEXT("gear")) == nullptr
				&& ExoIndustry::FindRefinerRecipe(TEXT("wire")) == nullptr
				&& ExoIndustry::FindRefinerRecipe(TEXT("silicon")) == nullptr
				&& ExoIndustry::FindRefinerRecipe(NAME_None) == nullptr, TEXT("FindRefinerRecipe matches ores + soil/sand (assembler recipes excluded)"));
			T.Check(ExoIndustry::FindRecipe(TEXT("refine_iron"))->InputCount == 2 && ExoIndustry::FindRecipe(TEXT("refine_iron"))->TimeSeconds == 3.0f && ExoIndustry::FindRecipe(TEXT("refine_iron"))->PowerW == 25.0f
				&& ExoIndustry::FindRecipe(TEXT("refine_gold"))->InputCount == 2 && ExoIndustry::FindRecipe(TEXT("refine_gold"))->TimeSeconds == 4.0f && ExoIndustry::FindRecipe(TEXT("refine_gold"))->PowerW == 30.0f
				&& ExoIndustry::FindRecipe(TEXT("refine_uranium"))->InputCount == 3 && ExoIndustry::FindRecipe(TEXT("refine_uranium"))->TimeSeconds == 5.0f && ExoIndustry::FindRecipe(TEXT("refine_uranium"))->PowerW == 35.0f
				&& ExoIndustry::FindRecipe(TEXT("refine_philonite"))->InputCount == 3 && ExoIndustry::FindRecipe(TEXT("refine_philonite"))->TimeSeconds == 6.0f && ExoIndustry::FindRecipe(TEXT("refine_philonite"))->PowerW == 40.0f
				&& ExoIndustry::FindRecipe(TEXT("refine_cobalt"))->InputCount == 3 && ExoIndustry::FindRecipe(TEXT("refine_cobalt"))->TimeSeconds == 5.0f && ExoIndustry::FindRecipe(TEXT("refine_cobalt"))->PowerW == 35.0f
				&& ExoIndustry::FindRecipe(TEXT("refine_silver"))->TimeSeconds == 4.0f && ExoIndustry::FindRecipe(TEXT("refine_copper"))->TimeSeconds == 3.0f
				&& ExoIndustry::FindRecipe(TEXT("refine_soil"))->InputCount == 2 && ExoIndustry::FindRecipe(TEXT("refine_soil"))->OutputItem == FName(TEXT("sand")) && ExoIndustry::FindRecipe(TEXT("refine_soil"))->TimeSeconds == 2.0f && ExoIndustry::FindRecipe(TEXT("refine_soil"))->PowerW == 20.0f
				&& ExoIndustry::FindRecipe(TEXT("refine_silicon"))->InputCount == 2 && ExoIndustry::FindRecipe(TEXT("refine_silicon"))->OutputItem == FName(TEXT("silicon")) && ExoIndustry::FindRecipe(TEXT("refine_silicon"))->TimeSeconds == 3.0f && ExoIndustry::FindRecipe(TEXT("refine_silicon"))->PowerW == 25.0f,
				TEXT("refiner recipe table matches spec (2-3 ore -> 1 ingot, 3-6 s, 25-40 W; Stage 5.8: 2 soil -> 1 sand 2 s 20 W, 2 sand -> 1 silicon 3 s 25 W)"));

			TArray<FExoCraftIngredient> Ings;
			const FExoMachineRecipe* Circuit = ExoIndustry::FindRecipe(TEXT("asm_circuit"));
			ExoIndustry::GetRecipeIngredients(*Circuit, Ings);
			const bool bCircuitOk = Ings.Num() == 3 && Ings[0].ItemId == FName(TEXT("gold_ingot")) && Ings[0].Count == 1
				&& Ings[1].ItemId == FName(TEXT("wire")) && Ings[1].Count == 2
				&& Ings[2].ItemId == FName(TEXT("silicon")) && Ings[2].Count == 1
				&& Circuit->OutputItem == FName(TEXT("circuit")) && Circuit->OutputCount == 1 && Circuit->TimeSeconds == 4.0f && Circuit->PowerW == 30.0f;
			const FExoMachineRecipe* Motor = ExoIndustry::FindRecipe(TEXT("asm_motor"));
			ExoIndustry::GetRecipeIngredients(*Motor, Ings);
			bool bMotorOk = Ings.Num() == 3 && Motor->OutputItem == FName(TEXT("motor")) && Motor->OutputCount == 1 && Motor->TimeSeconds == 5.0f && Motor->PowerW == 35.0f;
			int32 Gear = 0, Coil = 0, Steel = 0;
			for (const FExoCraftIngredient& Ing : Ings)
			{
				if (Ing.ItemId == FName(TEXT("gear")) && Ing.Count == 1) ++Gear;
				else if (Ing.ItemId == FName(TEXT("copper_coil")) && Ing.Count == 1) ++Coil;
				else if (Ing.ItemId == FName(TEXT("steel_plate")) && Ing.Count == 1) ++Steel;
			}
			bMotorOk = bMotorOk && Gear == 1 && Coil == 1 && Steel == 1;
			const FExoMachineRecipe* WireRecipe = ExoIndustry::FindRecipe(TEXT("asm_wire"));
			ExoIndustry::GetRecipeIngredients(*WireRecipe, Ings);
			const bool bWireOk = Ings.Num() == 1 && Ings[0].ItemId == FName(TEXT("copper_ingot")) && Ings[0].Count == 1 && WireRecipe->OutputCount == 2 && WireRecipe->TimeSeconds == 2.0f && WireRecipe->PowerW == 20.0f;
			const FExoMachineRecipe* GearR = ExoIndustry::FindRecipe(TEXT("asm_gear"));
			ExoIndustry::GetRecipeIngredients(*GearR, Ings);
			const bool bGearOk = Ings.Num() == 1 && Ings[0].ItemId == FName(TEXT("iron_ingot")) && Ings[0].Count == 1 && GearR->OutputCount == 1 && GearR->TimeSeconds == 2.0f && GearR->PowerW == 20.0f;
			const FExoMachineRecipe* SteelR = ExoIndustry::FindRecipe(TEXT("asm_steel_plate"));
			ExoIndustry::GetRecipeIngredients(*SteelR, Ings);
			const bool bSteelOk = Ings.Num() == 1 && Ings[0].ItemId == FName(TEXT("iron_ingot")) && Ings[0].Count == 2 && SteelR->TimeSeconds == 3.0f && SteelR->PowerW == 25.0f;
			T.Check(bCircuitOk && bMotorOk && bWireOk && bGearOk && bSteelOk, TEXT("assembler recipes: GetRecipeIngredients returns all ingredients (circuit 1 gold+2 wire+1 silicon, motor 1 gear+1 copper_coil+1 metal plate)"));

			// Stage 5.2: exact table for the 10 regular + 6 rare recipes.
			auto RecipeMatches = [](const TCHAR* Id, const TCHAR* Machine, const TCHAR* Output, int32 OutCount, float Time, float Power,
				std::initializer_list<TPair<const TCHAR*, int32>> Expected) -> bool
			{
				const FExoMachineRecipe* R = ExoIndustry::FindRecipe(FName(Id));
				if (!R || R->Machine != FName(Machine) || R->OutputItem != FName(Output) || R->OutputCount != OutCount
					|| !FMath::IsNearlyEqual(R->TimeSeconds, Time, 0.001f) || !FMath::IsNearlyEqual(R->PowerW, Power, 0.001f))
				{
					return false;
				}
				TArray<FExoCraftIngredient> Ings2;
				ExoIndustry::GetRecipeIngredients(*R, Ings2);
				if (Ings2.Num() != static_cast<int32>(Expected.size()))
				{
					return false;
				}
				for (const TPair<const TCHAR*, int32>& E : Expected)
				{
					bool bFound = false;
					for (const FExoCraftIngredient& I : Ings2)
					{
						if (I.ItemId == FName(E.Key) && I.Count == E.Value) { bFound = true; break; }
					}
					if (!bFound) return false;
				}
				return true;
			};
			const bool bRegularTable =
				RecipeMatches(TEXT("asm_gear"), TEXT("assembler"), TEXT("gear"), 1, 2.0f, 20.0f, { {TEXT("iron_ingot"), 1} })
				&& RecipeMatches(TEXT("asm_wire"), TEXT("assembler"), TEXT("wire"), 2, 2.0f, 20.0f, { {TEXT("copper_ingot"), 1} })
				&& RecipeMatches(TEXT("asm_steel_plate"), TEXT("assembler"), TEXT("steel_plate"), 1, 3.0f, 25.0f, { {TEXT("iron_ingot"), 2} })
				&& RecipeMatches(TEXT("asm_metal_pipe"), TEXT("assembler"), TEXT("metal_pipe"), 1, 3.0f, 25.0f, { {TEXT("steel_plate"), 2} })
				&& RecipeMatches(TEXT("asm_metal_grid"), TEXT("assembler"), TEXT("metal_grid"), 1, 2.0f, 20.0f, { {TEXT("steel_plate"), 1}, {TEXT("wire"), 1} })
				&& RecipeMatches(TEXT("asm_copper_coil"), TEXT("assembler"), TEXT("copper_coil"), 1, 3.0f, 25.0f, { {TEXT("copper_ingot"), 2}, {TEXT("wire"), 1} })
				&& RecipeMatches(TEXT("asm_circuit"), TEXT("assembler"), TEXT("circuit"), 1, 4.0f, 30.0f, { {TEXT("gold_ingot"), 1}, {TEXT("wire"), 2}, {TEXT("silicon"), 1} })
				&& RecipeMatches(TEXT("asm_bearing"), TEXT("assembler"), TEXT("bearing"), 1, 3.0f, 25.0f, { {TEXT("steel_plate"), 1}, {TEXT("gear"), 1} })
				&& RecipeMatches(TEXT("asm_fasteners"), TEXT("assembler"), TEXT("fasteners"), 4, 2.0f, 20.0f, { {TEXT("steel_plate"), 1} })
				&& RecipeMatches(TEXT("asm_motor"), TEXT("assembler"), TEXT("motor"), 1, 5.0f, 35.0f, { {TEXT("gear"), 1}, {TEXT("copper_coil"), 1}, {TEXT("steel_plate"), 1} })
				// Stage 5.8 silicon chain: glass and photovoltaic cells
				&& RecipeMatches(TEXT("asm_glass"), TEXT("assembler"), TEXT("glass"), 1, 3.0f, 25.0f, { {TEXT("silicon"), 2} })
				&& RecipeMatches(TEXT("asm_solar_cell"), TEXT("assembler"), TEXT("solar_cell"), 2, 3.0f, 25.0f, { {TEXT("silicon"), 2}, {TEXT("wire"), 1} });
			const bool bRareTable =
				RecipeMatches(TEXT("asm_servo_drive"), TEXT("assembler_advanced"), TEXT("servo_drive"), 1, 8.0f, 50.0f, { {TEXT("motor"), 1}, {TEXT("gear"), 1}, {TEXT("circuit"), 1}, {TEXT("wire"), 1} })
				&& RecipeMatches(TEXT("asm_energy_cell"), TEXT("assembler_advanced"), TEXT("energy_cell"), 1, 10.0f, 55.0f, { {TEXT("uranium_ingot"), 1}, {TEXT("cobalt_ingot"), 1}, {TEXT("circuit"), 1}, {TEXT("wire"), 2} })
				&& RecipeMatches(TEXT("asm_composite_plate"), TEXT("assembler_advanced"), TEXT("composite_plate"), 1, 8.0f, 50.0f, { {TEXT("steel_plate"), 2}, {TEXT("cobalt_ingot"), 1}, {TEXT("metal_grid"), 1} })
				&& RecipeMatches(TEXT("asm_philonite_core"), TEXT("assembler_advanced"), TEXT("philonite_core"), 1, 12.0f, 65.0f, { {TEXT("philonite_ingot"), 1}, {TEXT("energy_cell"), 1}, {TEXT("circuit"), 1}, {TEXT("wire"), 2} })
				&& RecipeMatches(TEXT("asm_gyro_stabilizer"), TEXT("assembler_advanced"), TEXT("gyro_stabilizer"), 1, 10.0f, 60.0f, { {TEXT("motor"), 1}, {TEXT("bearing"), 2}, {TEXT("servo_drive"), 1}, {TEXT("circuit"), 1} })
				&& RecipeMatches(TEXT("asm_ion_thruster"), TEXT("assembler_advanced"), TEXT("ion_thruster"), 1, 14.0f, 75.0f, { {TEXT("philonite_core"), 1}, {TEXT("composite_plate"), 1}, {TEXT("servo_drive"), 1}, {TEXT("metal_pipe"), 2}, {TEXT("circuit"), 1} })
				&& RecipeMatches(TEXT("asm_processor"), TEXT("assembler_advanced"), TEXT("processor"), 1, 8.0f, 50.0f, { {TEXT("silicon"), 2}, {TEXT("circuit"), 1}, {TEXT("wire"), 2} });
			T.Check(bRegularTable && bRareTable, TEXT("Stage 5.2/5.8 recipes: 12 regular (assembler: 10 + asm_glass, asm_solar_cell) + 7 rare (assembler_advanced: 6 + asm_processor) exact outputs, ingredients, times and power"));

			// Stage 5.2 API: IsAdvancedRecipe / RecipeAllowedForBlock / RecipesForBlock matrix.
			const FExoBlockDef* RealRefiner = ExoBlocks::Find(TEXT("refiner"));
			const FExoBlockDef* RealAssembler = ExoBlocks::Find(TEXT("assembler"));
			const FExoBlockDef* RealAdvanced = ExoBlocks::Find(TEXT("assembler_advanced"));
			const FExoBlockDef* RealContainer = ExoBlocks::Find(TEXT("container"));
			if (RealRefiner && RealAssembler && RealAdvanced && RealContainer)
			{
				const FExoMachineRecipe* Regular = ExoIndustry::FindRecipe(TEXT("asm_gear"));
				const FExoMachineRecipe* Rare = ExoIndustry::FindRecipe(TEXT("asm_ion_thruster"));
				const FExoMachineRecipe* RefR = ExoIndustry::FindRecipe(TEXT("refine_iron"));
				const bool bMatrix =
					ExoIndustry::RecipeAllowedForBlock(*RealRefiner, *RefR) && !ExoIndustry::RecipeAllowedForBlock(*RealRefiner, *Regular) && !ExoIndustry::RecipeAllowedForBlock(*RealRefiner, *Rare)
					&& ExoIndustry::RecipeAllowedForBlock(*RealAssembler, *Regular) && !ExoIndustry::RecipeAllowedForBlock(*RealAssembler, *Rare) && !ExoIndustry::RecipeAllowedForBlock(*RealAssembler, *RefR)
					&& ExoIndustry::RecipeAllowedForBlock(*RealAdvanced, *Regular) && ExoIndustry::RecipeAllowedForBlock(*RealAdvanced, *Rare) && !ExoIndustry::RecipeAllowedForBlock(*RealAdvanced, *RefR)
					&& !ExoIndustry::RecipeAllowedForBlock(*RealContainer, *Regular) && !ExoIndustry::RecipeAllowedForBlock(*RealContainer, *Rare) && !ExoIndustry::RecipeAllowedForBlock(*RealContainer, *RefR)
					&& ExoIndustry::RecipesForBlock(*RealRefiner).Num() == 9 && ExoIndustry::RecipesForBlock(*RealAssembler).Num() == 12
					&& ExoIndustry::RecipesForBlock(*RealAdvanced).Num() == 19 && ExoIndustry::RecipesForBlock(*RealContainer).Num() == 0
					&& ExoIndustry::IsAdvancedRecipe(*Rare) && !ExoIndustry::IsAdvancedRecipe(*Regular) && !ExoIndustry::IsAdvancedRecipe(*RefR)
					&& ExoIndustry::IsAssemblerRecipe(*Regular) && ExoIndustry::IsAssemblerRecipe(*Rare) && !ExoIndustry::IsAssemblerRecipe(*RefR);
				T.Check(bMatrix, TEXT("Stage 5.2/5.8 API: RecipeAllowedForBlock matrix (refiner=9, assembler=12 regular only, advanced=19 regular+rare, container=0) and IsAdvancedRecipe/IsAssemblerRecipe"));
			}
			else
			{
				T.Check(false, TEXT("Stage 5.2 API: block definitions missing (refiner/assembler/assembler_advanced/container)"));
			}

			const TArray<const FExoMachineRecipe*> Asm = ExoIndustry::AssemblerRecipes();
			const TArray<const FExoMachineRecipe*> ProdWire = ExoIndustry::RecipesProducing(TEXT("wire"));
			const TArray<const FExoMachineRecipe*> ProdMotor = ExoIndustry::RecipesProducing(TEXT("motor"));
			const TArray<const FExoMachineRecipe*> ProdIngot = ExoIndustry::RecipesProducing(TEXT("iron_ingot"));
			const TArray<const FExoMachineRecipe*> ProdIon = ExoIndustry::RecipesProducing(TEXT("ion_thruster"));
			T.Check(Asm.Num() == 19 && Asm[0] == GearR && Asm[10] == ExoIndustry::FindRecipe(TEXT("asm_glass")) && Asm[11] == ExoIndustry::FindRecipe(TEXT("asm_solar_cell"))
				&& Asm[15] == ExoIndustry::FindRecipe(TEXT("asm_philonite_core")) && Asm[17] == ExoIndustry::FindRecipe(TEXT("asm_ion_thruster"))
				&& Asm[18] == ExoIndustry::FindRecipe(TEXT("asm_processor"))
				&& ProdWire.Num() == 1 && ProdWire[0] == WireRecipe && ProdMotor.Num() == 1 && ProdMotor[0] == Motor && ProdIngot.Num() == 0
				&& ProdIon.Num() == 1 && ProdIon[0] == ExoIndustry::FindRecipe(TEXT("asm_ion_thruster"))
				&& ExoIndustry::RecipesProducing(TEXT("glass")).Num() == 1 && ExoIndustry::RecipesProducing(TEXT("processor")).Num() == 1,
				TEXT("AssemblerRecipes = 19 (regular + rare in definition order; Stage 5.8 asm_glass/asm_solar_cell regular, asm_processor rare), RecipesProducing(wire/motor/iron_ingot/ion_thruster/glass/processor) = 1/1/0/1/1/1"));
			T.Check(ExoIndustry::IsRefinerInput(TEXT("iron_ore")) && !ExoIndustry::IsRefinerInput(TEXT("iron_ingot"))
				&& ExoIndustry::IsAssemblerIngredient(TEXT("gold_ingot")) && ExoIndustry::IsAssemblerIngredient(TEXT("wire")) && ExoIndustry::IsAssemblerIngredient(TEXT("steel_plate"))
				&& ExoIndustry::IsAssemblerIngredient(TEXT("servo_drive")) && ExoIndustry::IsAssemblerIngredient(TEXT("energy_cell")) && ExoIndustry::IsAssemblerIngredient(TEXT("philonite_ingot"))
				&& ExoIndustry::IsAssemblerIngredient(TEXT("circuit")) && !ExoIndustry::IsAssemblerIngredient(TEXT("iron_ore")) && !ExoIndustry::IsAssemblerIngredient(TEXT("stone")),
				TEXT("IsRefinerInput / IsAssemblerIngredient classify correctly (advanced ingredients included)"));
			T.Check(!ExoIndustry::RecipeName(*Motor).IsEmpty() && ExoIndustry::RecipeName(*Motor) == ExoIndustry::RecipeNameById(TEXT("asm_motor"))
				&& ExoIndustry::RecipeName(*Motor) == ExoLoc::Tr(TEXT("Мотор"), TEXT("Motor")) && ExoIndustry::RecipeNameById(TEXT("nope")).IsEmpty(),
				TEXT("RecipeName localized via EXOLOC, RecipeNameById resolves"));
		}

		// ============================================================== refiner
		{
			// --- basic cycle: starts, requests 25 W, consumes at completion
			FExoStructure S;
			const int32 R = AddMachineBlock(S, TestRefinerId);
			PutInput(S, R, 0, TEXT("iron_ore"), 2);
			TickWithPower(S, 1.0f, true);
			FExoBlockInstance& M = S.Blocks[R];
			T.Check(M.MachineState == EExoMachineState::Working && M.bRequestPower && M.RequestedPowerW == 25.0f
				&& M.CurrentRecipe == FName(TEXT("refine_iron")) && M.ProgressTotal == 3.0f
				&& FMath::IsNearlyEqual(M.ProgressSeconds, 1.0f, 0.01f) && InCount(S, R, TEXT("iron_ore")) == 2 && OutCount(S, R, TEXT("iron_ingot")) == 0,
				TEXT("refiner starts refine_iron, requests 25 W, keeps ore in input while working"));
			TickWithPower(S, 2.0f, true);
			T.Check(OutCount(S, R, TEXT("iron_ingot")) == 1 && InCount(S, R, TEXT("iron_ore")) == 0
				&& M.CurrentRecipe.IsNone() && M.ProgressSeconds == 0.0f && M.MachineState == EExoMachineState::Working,
				TEXT("refiner completes cycle: consumes 2 iron_ore, outputs 1 iron_ingot, resets progress"));
			TickWithPower(S, 0.1f, true);
			T.Check(M.MachineState == EExoMachineState::NoInput && !M.bRequestPower && M.RequestedPowerW == 0.0f,
				TEXT("refiner with no ore: NoInput, zero power request"));
		}
		{
			// --- no power: no progress, request stays high, resumes when powered
			FExoStructure S;
			const int32 R = AddMachineBlock(S, TestRefinerId);
			PutInput(S, R, 0, TEXT("iron_ore"), 4);
			TickWithPower(S, 1.0f, false);
			FExoBlockInstance& M = S.Blocks[R];
			T.Check(M.MachineState == EExoMachineState::NoPower && M.bRequestPower && M.RequestedPowerW == 25.0f
				&& M.ProgressSeconds == 0.0f && InCount(S, R, TEXT("iron_ore")) == 4 && OutCount(S, R, TEXT("iron_ingot")) == 0,
				TEXT("refiner without power: NoPower, no progress, keeps bRequestPower"));
			TickWithPower(S, 3.0f, true);
			T.Check(OutCount(S, R, TEXT("iron_ingot")) == 1, TEXT("refiner resumes after power is supplied"));
		}
		{
			// --- output full blocks work, freeing output resumes
			FExoStructure S;
			const int32 R = AddMachineBlock(S, TestRefinerId);
			for (int32 Slot = 0; Slot < 4; ++Slot) PutOutput(S, R, Slot, TEXT("plank"), 99);
			PutInput(S, R, 0, TEXT("iron_ore"), 2);
			TickWithPower(S, 1.0f, true);
			FExoBlockInstance& M = S.Blocks[R];
			T.Check(M.MachineState == EExoMachineState::OutputFull && !M.bRequestPower && M.ProgressSeconds == 0.0f
				&& InCount(S, R, TEXT("iron_ore")) == 2 && OutCount(S, R, TEXT("iron_ingot")) == 0,
				TEXT("refiner with full output: OutputFull, no request, ore not consumed"));
			S.Blocks[R].OutputItems[0].Clear();
			TickWithPower(S, 3.0f, true);
			T.Check(OutCount(S, R, TEXT("iron_ingot")) == 1 && InCount(S, R, TEXT("iron_ore")) == 0 && OutCount(S, R, TEXT("plank")) == 297,
				TEXT("refiner resumes when an output slot is freed"));
		}
		{
			// --- disabling stops; progress pauses and resumes
			FExoStructure S;
			const int32 R = AddMachineBlock(S, TestRefinerId, 100, false);
			PutInput(S, R, 0, TEXT("iron_ore"), 2);
			TickWithPower(S, 1.0f, true);
			FExoBlockInstance& M = S.Blocks[R];
			T.Check(M.MachineState == EExoMachineState::Off && !M.bRequestPower && M.RequestedPowerW == 0.0f && M.ProgressSeconds == 0.0f && OutCount(S, R, TEXT("iron_ingot")) == 0,
				TEXT("disabled refiner: Off, zero power request, no progress"));
			M.bEnabled = true;
			TickWithPower(S, 1.0f, true);
			const float ProgressBefore = M.ProgressSeconds;
			M.bEnabled = false;
			TickWithPower(S, 1.0f, true);
			T.Check(M.MachineState == EExoMachineState::Off && !M.bRequestPower && FMath::IsNearlyEqual(M.ProgressSeconds, ProgressBefore, 0.001f) && OutCount(S, R, TEXT("iron_ingot")) == 0,
				TEXT("disabling mid-cycle pauses refiner progress (no request, no output)"));
			M.bEnabled = true;
			TickWithPower(S, 2.0f, true);
			T.Check(OutCount(S, R, TEXT("iron_ingot")) == 1 && InCount(S, R, TEXT("iron_ore")) == 0, TEXT("re-enabled refiner completes paused cycle"));
		}
		{
			// --- continuous cycles from a larger batch
			FExoStructure S;
			const int32 R = AddMachineBlock(S, TestRefinerId);
			PutInput(S, R, 0, TEXT("iron_ore"), 5);
			RunTicks(S, 60, 0.5f, true);
			FExoBlockInstance& M = S.Blocks[R];
			T.Check(OutCount(S, R, TEXT("iron_ingot")) == 2 && InCount(S, R, TEXT("iron_ore")) == 1 && M.MachineState == EExoMachineState::NoInput && !M.bRequestPower,
				TEXT("refiner runs continuous cycles: 5 iron_ore -> 2 iron_ingot + 1 leftover ore"));
		}
		{
			// --- incomplete + wrong item
			FExoStructure S;
			const int32 R = AddMachineBlock(S, TestRefinerId, 50);
			PutInput(S, R, 0, TEXT("iron_ore"), 2);
			TickWithPower(S, 5.0f, true);
			T.Check(S.Blocks[R].MachineState == EExoMachineState::Off && !S.Blocks[R].bRequestPower && OutCount(S, R, TEXT("iron_ingot")) == 0 && InCount(S, R, TEXT("iron_ore")) == 2,
				TEXT("incomplete refiner (Progress < 100) is Off and does not process"));

			FExoStructure S2;
			const int32 R2 = AddMachineBlock(S2, TestRefinerId);
			PutInput(S2, R2, 0, TEXT("stone"), 5);
			PutInput(S2, R2, 1, TEXT("gear"), 2);
			TickWithPower(S2, 5.0f, true);
			T.Check(S2.Blocks[R2].MachineState == EExoMachineState::NoInput && InCount(S2, R2, TEXT("stone")) == 5 && InCount(S2, R2, TEXT("gear")) == 2 && OutCount(S2, R2, TEXT("iron_ingot")) == 0,
				TEXT("refiner ignores non-refinable items (wrong items not consumed)"));
		}
		{
			// --- input slot order decides recipe priority
			FExoStructure S;
			const int32 R = AddMachineBlock(S, TestRefinerId);
			PutInput(S, R, 0, TEXT("copper_ore"), 2);
			PutInput(S, R, 1, TEXT("iron_ore"), 2);
			TickWithPower(S, 0.5f, true);
			T.Check(S.Blocks[R].CurrentRecipe == FName(TEXT("refine_copper")), TEXT("refiner picks the recipe of the first input slot with a full batch"));
			RunTicks(S, 10, 0.5f, true);
			T.Check(OutCount(S, R, TEXT("copper_ingot")) == 1 && InCount(S, R, TEXT("iron_ore")) == 2 && S.Blocks[R].CurrentRecipe == FName(TEXT("refine_iron")),
				TEXT("refiner starts the next ore (iron) after copper cycle"));
		}
		{
			// --- all 7 refiner recipes through the live registry
			const TCHAR* Ores[7] = { TEXT("iron_ore"), TEXT("copper_ore"), TEXT("gold_ore"), TEXT("silver_ore"), TEXT("uranium_ore"), TEXT("cobalt_ore"), TEXT("philonite_ore") };
			const TCHAR* Ingots[7] = { TEXT("iron_ingot"), TEXT("copper_ingot"), TEXT("gold_ingot"), TEXT("silver_ingot"), TEXT("uranium_ingot"), TEXT("cobalt_ingot"), TEXT("philonite_ingot") };
			const float Times[7] = { 3.0f, 3.0f, 4.0f, 4.0f, 5.0f, 5.0f, 6.0f };
			bool bAllOk = true;
			for (int32 i = 0; i < 7; ++i)
			{
				FExoStructure S;
				const int32 R = AddMachineBlock(S, TestRefinerId);
				PutInput(S, R, 0, Ores[i], 3);
				const int32 Ticks = FMath::CeilToInt((Times[i] + 0.5f) / 0.25f);
				RunTicks(S, Ticks, 0.25f, true);
				const FExoMachineRecipe* Rec = ExoIndustry::FindRefinerRecipe(Ores[i]);
				const int32 ExpectedLeft = Rec ? (3 - Rec->InputCount) : -1;
				if (OutCount(S, R, Ingots[i]) != 1 || InCount(S, R, Ores[i]) != ExpectedLeft)
				{
					bAllOk = false;
				}
			}
			T.Check(bAllOk, TEXT("all 7 refiner recipes run from the registry (ore -> matching ingot)"));
		}
		{
			// --- real registry block def integration ("refiner")
			ExoBlocks::EnsureInit();
			const FExoBlockDef* RealRefiner = ExoBlocks::Find(TEXT("refiner"));
			const FExoBlockDef* RealAssembler = ExoBlocks::Find(TEXT("assembler"));
			T.Check(RealRefiner && RealAssembler && RealRefiner->Family == EExoBlockFamily::Refiner && RealAssembler->Family == EExoBlockFamily::Assembler
				&& RealRefiner->bConsumesPower && RealRefiner->bStoresItems && RealRefiner->InputSlots > 0 && RealRefiner->OutputSlots > 0
				&& RealAssembler->bConsumesPower && RealAssembler->bStoresItems && RealAssembler->InputSlots > 0 && RealAssembler->OutputSlots > 0,
				TEXT("ExoBlocks registry defines refiner & assembler (power consumers with input/output slots)"));
			if (RealRefiner && RealAssembler)
			{
				FExoStructure S;
				const int32 R = AddMachineBlock(S, TEXT("refiner"));
				PutInput(S, R, 0, TEXT("iron_ore"), 2);
				RunTicks(S, 40, 0.1f, true);
				T.Check(OutCount(S, R, TEXT("iron_ingot")) == 1 && InCount(S, R, TEXT("iron_ore")) == 0,
					TEXT("refiner with the real registry def smelts iron_ore -> iron_ingot"));

				FExoStructure S2;
				const int32 A = AddMachineBlock(S2, TEXT("assembler"));
				TArray<FExoItemStack>& In = S2.Blocks[A].InputItems;
				if (In.Num() < 4) In.SetNum(4);
				In[0].ItemId = FName(TEXT("gold_ingot")); In[0].Count = 1;
				In[1].ItemId = FName(TEXT("wire")); In[1].Count = 2;
				In[2].ItemId = FName(TEXT("silicon")); In[2].Count = 1;
				AddQueue(S2, A, TEXT("asm_circuit"), 1);
				RunTicks(S2, 60, 0.1f, true);
				T.Check(OutCount(S2, A, TEXT("circuit")) == 1 && S2.Blocks[A].Queue.Num() == 0,
					TEXT("assembler with the real registry def crafts asm_circuit"));
			}
		}

		// ============================================================== assembler
		{
			// --- asm_circuit multi-ingredient: consumed at cycle start, product after 4 s
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("gold_ingot"), 1);
			PutInput(S, A, 1, TEXT("wire"), 2);
			PutInput(S, A, 2, TEXT("iron_ingot"), 5);
			PutInput(S, A, 3, TEXT("silicon"), 1);
			AddQueue(S, A, TEXT("asm_circuit"), 1);
			TickWithPower(S, 0.5f, true);
			FExoBlockInstance& M = S.Blocks[A];
			T.Check(M.CurrentRecipe == FName(TEXT("asm_circuit")) && M.ProgressTotal == 4.0f && M.ProgressSeconds == 0.5f
				&& M.MachineState == EExoMachineState::Working && M.bRequestPower && M.RequestedPowerW == 30.0f
				&& InCount(S, A, TEXT("gold_ingot")) == 0 && InCount(S, A, TEXT("wire")) == 0 && InCount(S, A, TEXT("silicon")) == 0 && InCount(S, A, TEXT("iron_ingot")) == 5
				&& OutCount(S, A, TEXT("circuit")) == 0 && M.Queue.Num() == 1 && M.Queue[0].Count == 1,
				TEXT("assembler asm_circuit consumes 1 gold_ingot + 2 wire + 1 silicon at cycle start, requests 30 W"));
			TickWithPower(S, 3.6f, true);
			T.Check(OutCount(S, A, TEXT("circuit")) == 1 && M.Queue.Num() == 0 && M.CurrentRecipe.IsNone() && M.ProgressSeconds == 0.0f && InCount(S, A, TEXT("iron_ingot")) == 5,
				TEXT("assembler asm_circuit outputs 1 circuit after 4 s and removes the finished queue entry"));
			TickWithPower(S, 0.1f, true);
			T.Check(M.MachineState == EExoMachineState::Idle && !M.bRequestPower, TEXT("assembler with empty queue: Idle, zero power request"));
		}
		{
			// --- asm_motor multi-ingredient (3 ingredients)
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("gear"), 1);
			PutInput(S, A, 1, TEXT("copper_coil"), 1);
			PutInput(S, A, 2, TEXT("steel_plate"), 1);
			PutInput(S, A, 3, TEXT("iron_ingot"), 5);
			AddQueue(S, A, TEXT("asm_motor"), 1);
			TickWithPower(S, 0.1f, true);
			FExoBlockInstance& M = S.Blocks[A];
			const bool bConsumed = InCount(S, A, TEXT("gear")) == 0 && InCount(S, A, TEXT("copper_coil")) == 0 && InCount(S, A, TEXT("steel_plate")) == 0 && InCount(S, A, TEXT("iron_ingot")) == 5;
			T.Check(bConsumed && M.CurrentRecipe == FName(TEXT("asm_motor")) && M.ProgressTotal == 5.0f && M.RequestedPowerW == 35.0f, TEXT("assembler asm_motor consumes gear + copper_coil + steel_plate at cycle start (leaves other items)"));
			RunTicks(S, 60, 0.1f, true);
			T.Check(OutCount(S, A, TEXT("motor")) == 1 && InCount(S, A, TEXT("gear")) == 0 && InCount(S, A, TEXT("copper_coil")) == 0 && InCount(S, A, TEXT("steel_plate")) == 0 && InCount(S, A, TEXT("iron_ingot")) == 5 && M.Queue.Num() == 0,
				TEXT("assembler asm_motor outputs exactly 1 motor after 5 s"));
		}
		{
			// --- missing input: NoInput, nothing consumed; resumes when supplied
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("gold_ingot"), 1);
			AddQueue(S, A, TEXT("asm_circuit"), 1);
			RunTicks(S, 5, 1.0f, true);
			FExoBlockInstance& M = S.Blocks[A];
			T.Check(M.MachineState == EExoMachineState::NoInput && !M.bRequestPower && M.RequestedPowerW == 0.0f && M.CurrentRecipe.IsNone()
				&& InCount(S, A, TEXT("gold_ingot")) == 1 && M.Queue.Num() == 1 && M.ProgressSeconds == 0.0f && OutCount(S, A, TEXT("circuit")) == 0,
				TEXT("assembler missing ingredient: NoInput, no power request, nothing consumed"));
			PutInput(S, A, 1, TEXT("wire"), 2);
			PutInput(S, A, 2, TEXT("silicon"), 1);
			TickWithPower(S, 0.1f, true);
			const bool bStarted = M.CurrentRecipe == FName(TEXT("asm_circuit")) && InCount(S, A, TEXT("gold_ingot")) == 0 && InCount(S, A, TEXT("wire")) == 0 && InCount(S, A, TEXT("silicon")) == 0;
			RunTicks(S, 50, 0.1f, true);
			T.Check(bStarted && OutCount(S, A, TEXT("circuit")) == 1 && M.Queue.Num() == 0, TEXT("assembler starts once the missing ingredient arrives"));
		}
		{
			// --- queue counts decremented, order respected
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("iron_ingot"), 5);
			PutInput(S, A, 1, TEXT("copper_ingot"), 2);
			AddQueue(S, A, TEXT("asm_gear"), 2);
			AddQueue(S, A, TEXT("asm_wire"), 1);
			RunTicks(S, 25, 0.1f, true); // 2.5 s -> first gear done
			FExoBlockInstance& M = S.Blocks[A];
			T.Check(OutCount(S, A, TEXT("gear")) == 1 && OutCount(S, A, TEXT("wire")) == 0 && M.Queue.Num() == 2 && M.Queue[0].RecipeId == FName(TEXT("asm_gear")) && M.Queue[0].Count == 1,
				TEXT("assembler processes queue[0] first and decrements its count (gear x2 -> 1 gear done, count 1)"));
			RunTicks(S, 80, 0.1f, true);
			T.Check(OutCount(S, A, TEXT("gear")) == 2 && OutCount(S, A, TEXT("wire")) == 2 && M.Queue.Num() == 0
				&& InCount(S, A, TEXT("iron_ingot")) == 3 && InCount(S, A, TEXT("copper_ingot")) == 1 && M.MachineState == EExoMachineState::Idle,
				TEXT("assembler finishes queue: gear x2 + wire x1 (2 wire) -> queue empty, Idle, inputs spent exactly"));
		}
		{
			// --- priority order: queue front (steel_plate) before gear
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("iron_ingot"), 3);
			AddQueue(S, A, TEXT("asm_steel_plate"), 1);
			AddQueue(S, A, TEXT("asm_gear"), 1);
			RunTicks(S, 35, 0.1f, true); // 3.5 s
			T.Check(OutCount(S, A, TEXT("steel_plate")) == 1 && OutCount(S, A, TEXT("gear")) == 0 && S.Blocks[A].Queue.Num() == 1 && S.Blocks[A].Queue[0].RecipeId == FName(TEXT("asm_gear")),
				TEXT("assembler priority: Queue[0] steel_plate completes before gear"));
			RunTicks(S, 25, 0.1f, true);
			T.Check(OutCount(S, A, TEXT("gear")) == 1 && S.Blocks[A].Queue.Num() == 0 && InCount(S, A, TEXT("iron_ingot")) == 0,
				TEXT("assembler then runs Queue[1] gear (3 iron_ingot consumed in total)"));
		}
		{
			// --- output full pauses with ingredients reserved; resumes without double consumption
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("gear"), 1);
			PutInput(S, A, 1, TEXT("copper_coil"), 1);
			PutInput(S, A, 2, TEXT("steel_plate"), 1);
			AddQueue(S, A, TEXT("asm_motor"), 1);
			for (int32 Slot = 0; Slot < 4; ++Slot) PutOutput(S, A, Slot, TEXT("plank"), 99);
			TickWithPower(S, 0.5f, true);
			FExoBlockInstance& M = S.Blocks[A];
			T.Check(M.MachineState == EExoMachineState::OutputFull && !M.bRequestPower && M.RequestedPowerW == 0.0f && M.ProgressSeconds == 0.0f
				&& InCount(S, A, TEXT("gear")) == 0 && InCount(S, A, TEXT("copper_coil")) == 0 && InCount(S, A, TEXT("steel_plate")) == 0
				&& M.CurrentRecipe == FName(TEXT("asm_motor")) && M.Queue.Num() == 1 && M.Queue[0].Count == 1 && OutCount(S, A, TEXT("motor")) == 0,
				TEXT("assembler output full: OutputFull, no request, reserved ingredients stay consumed"));
			S.Blocks[A].OutputItems[2].Clear();
			TickWithPower(S, 1.0f, true);
			const float PausedProgress = M.ProgressSeconds;
			RunTicks(S, 60, 0.1f, true);
			T.Check(PausedProgress > 0.0f && OutCount(S, A, TEXT("motor")) == 1 && OutCount(S, A, TEXT("plank")) == 297 && M.Queue.Num() == 0 && M.CurrentRecipe.IsNone(),
				TEXT("freeing output slot resumes assembler and adds the single reserved motor"));
		}
		{
			// --- no power: reserved, no progress; later completes
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("gear"), 1);
			PutInput(S, A, 1, TEXT("copper_coil"), 1);
			PutInput(S, A, 2, TEXT("steel_plate"), 1);
			AddQueue(S, A, TEXT("asm_motor"), 1);
			RunTicks(S, 3, 0.5f, false);
			FExoBlockInstance& M = S.Blocks[A];
			T.Check(M.MachineState == EExoMachineState::NoPower && M.bRequestPower && M.RequestedPowerW == 35.0f && M.ProgressSeconds == 0.0f
				&& InCount(S, A, TEXT("gear")) == 0 && OutCount(S, A, TEXT("motor")) == 0 && M.CurrentRecipe == FName(TEXT("asm_motor")),
				TEXT("assembler without power: NoPower, reserved ingredients, zero progress"));
			RunTicks(S, 60, 0.1f, true);
			T.Check(OutCount(S, A, TEXT("motor")) == 1 && M.Queue.Num() == 0, TEXT("assembler completes after power is supplied"));
		}
		{
			// --- disabled assembler: Off, nothing consumed, progress preserved
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId, 100, false);
			PutInput(S, A, 0, TEXT("gear"), 1);
			PutInput(S, A, 1, TEXT("copper_coil"), 1);
			PutInput(S, A, 2, TEXT("steel_plate"), 1);
			AddQueue(S, A, TEXT("asm_motor"), 1);
			RunTicks(S, 3, 1.0f, true);
			FExoBlockInstance& M = S.Blocks[A];
			T.Check(M.MachineState == EExoMachineState::Off && !M.bRequestPower && InCount(S, A, TEXT("gear")) == 1 && InCount(S, A, TEXT("copper_coil")) == 1
				&& InCount(S, A, TEXT("steel_plate")) == 1 && M.Queue.Num() == 1 && M.ProgressSeconds == 0.0f,
				TEXT("disabled assembler: Off, no request, ingredients untouched"));
			M.bEnabled = true;
			TickWithPower(S, 1.0f, true);
			const float ProgressBefore = M.ProgressSeconds;
			M.bEnabled = false;
			TickWithPower(S, 1.0f, true);
			T.Check(M.MachineState == EExoMachineState::Off && !M.bRequestPower && FMath::IsNearlyEqual(M.ProgressSeconds, ProgressBefore, 0.001f) && OutCount(S, A, TEXT("motor")) == 0,
				TEXT("disabling mid-cycle pauses assembler progress"));
			M.bEnabled = true;
			TickWithPower(S, 4.0f, true);
			T.Check(OutCount(S, A, TEXT("motor")) == 1 && M.Queue.Num() == 0 && M.MachineState == EExoMachineState::Working, TEXT("re-enabled assembler completes motor cycle"));
		}
		{
			// --- incomplete assembler and invalid queue entries
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId, 99);
			PutInput(S, A, 0, TEXT("iron_ingot"), 1);
			AddQueue(S, A, TEXT("asm_gear"), 1);
			TickWithPower(S, 5.0f, true);
			T.Check(S.Blocks[A].MachineState == EExoMachineState::Off && !S.Blocks[A].bRequestPower && InCount(S, A, TEXT("iron_ingot")) == 1 && OutCount(S, A, TEXT("gear")) == 0,
				TEXT("incomplete assembler (Progress 99) is Off and consumes nothing"));

			FExoStructure S2;
			const int32 A2 = AddMachineBlock(S2, TestAssemblerId);
			PutInput(S2, A2, 0, TEXT("iron_ingot"), 1);
			// invalid entries: refiner recipe, unknown id, zero count, then a valid gear entry
			AddQueue(S2, A2, TEXT("refine_iron"), 1);
			AddQueue(S2, A2, TEXT("no_such_recipe"), 2);
			AddQueue(S2, A2, TEXT("asm_gear"), 0);
			AddQueue(S2, A2, TEXT("asm_gear"), 1);
			RunTicks(S2, 30, 0.1f, true);
			T.Check(OutCount(S2, A2, TEXT("gear")) == 1 && S2.Blocks[A2].Queue.Num() == 0 && InCount(S2, A2, TEXT("iron_ingot")) == 0,
				TEXT("assembler prunes invalid / zero-count queue entries and runs the next valid recipe"));
		}

		// ============================================================== Stage 5.2 advanced assembler
		{
			// --- regular assembler rejects rare recipes: queue front pruned, nothing consumed
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAssemblerId);
			PutInput(S, A, 0, TEXT("motor"), 1);
			PutInput(S, A, 1, TEXT("iron_ingot"), 1);
			PutInput(S, A, 2, TEXT("circuit"), 1);
			PutInput(S, A, 3, TEXT("wire"), 1);
			AddQueue(S, A, TEXT("asm_servo_drive"), 1);
			AddQueue(S, A, TEXT("asm_gear"), 1);
			RunTicks(S, 30, 0.1f, true);
			FExoBlockInstance& M = S.Blocks[A];
			T.Check(M.CurrentRecipe != FName(TEXT("asm_servo_drive")) && OutCount(S, A, TEXT("servo_drive")) == 0
				&& InCount(S, A, TEXT("motor")) == 1 && InCount(S, A, TEXT("circuit")) == 1 && InCount(S, A, TEXT("iron_ingot")) == 0 && OutCount(S, A, TEXT("gear")) == 1,
				TEXT("regular assembler rejects rare recipe (asm_servo_drive pruned, motor/circuit untouched) and runs the next regular recipe"));
		}
		{
			// --- advanced assembler runs a rare recipe (asm_servo_drive) with 120 W nominal and recipe power 50 W
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAdvancedId);
			PutInput(S, A, 0, TEXT("motor"), 1);
			PutInput(S, A, 1, TEXT("gear"), 1);
			PutInput(S, A, 2, TEXT("circuit"), 1);
			PutInput(S, A, 3, TEXT("wire"), 1);
			AddQueue(S, A, TEXT("asm_servo_drive"), 1);
			TickWithPower(S, 0.5f, true);
			FExoBlockInstance& M = S.Blocks[A];
			const bool bStarted = M.CurrentRecipe == FName(TEXT("asm_servo_drive")) && M.ProgressTotal == 8.0f && M.MachineState == EExoMachineState::Working
				&& M.bRequestPower && M.RequestedPowerW == 50.0f
				&& ExoIndustryInternal::FindBlockDef(FName(TestAdvancedId))->PowerUseW == 120.0f
				&& InCount(S, A, TEXT("motor")) == 0 && InCount(S, A, TEXT("gear")) == 0 && InCount(S, A, TEXT("circuit")) == 0 && InCount(S, A, TEXT("wire")) == 0;
			RunTicks(S, 90, 0.1f, true);
			T.Check(bStarted && OutCount(S, A, TEXT("servo_drive")) == 1 && M.Queue.Num() == 0,
				TEXT("advanced assembler crafts rare asm_servo_drive (8 s, RequestedPowerW 50, Def.PowerUseW 120) consuming motor+gear+circuit+wire"));
		}
		{
			// --- advanced assembler also runs regular recipes
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAdvancedId);
			PutInput(S, A, 0, TEXT("iron_ingot"), 1);
			AddQueue(S, A, TEXT("asm_gear"), 1);
			RunTicks(S, 30, 0.1f, true);
			T.Check(OutCount(S, A, TEXT("gear")) == 1 && S.Blocks[A].Queue.Num() == 0,
				TEXT("advanced assembler crafts regular asm_gear"));
		}
		{
			// --- advanced assembler rejects refiner recipes; real registry defs: assembler 60 W / advanced 120 W
			FExoStructure S;
			const int32 A = AddMachineBlock(S, TestAdvancedId);
			PutInput(S, A, 0, TEXT("iron_ore"), 2);
			AddQueue(S, A, TEXT("refine_iron"), 1);
			TickWithPower(S, 0.5f, true);
			const bool bRefinerRejected = S.Blocks[A].Queue.Num() == 0 && S.Blocks[A].MachineState == EExoMachineState::Idle && InCount(S, A, TEXT("iron_ore")) == 2;

			const FExoBlockDef* RealAsm = ExoBlocks::Find(TEXT("assembler"));
			const FExoBlockDef* RealAdv = ExoBlocks::Find(TEXT("assembler_advanced"));
			const bool bRealDefs = RealAsm && RealAdv && RealAsm->PowerUseW == 60.0f && RealAdv->PowerUseW == 120.0f
				&& RealAdv->InputSlots == 12 && RealAdv->OutputSlots == 6 && RealAdv->Family == EExoBlockFamily::AssemblerAdvanced
				&& ExoIndustryInternal::IsAssemblerDef(*RealAsm) && ExoIndustryInternal::IsAssemblerDef(*RealAdv)
				&& ExoIndustryInternal::IsMachineDef(*RealAdv) && ExoIndustryInternal::MachineAcceptsIngredient(*RealAsm, TEXT("wire"))
				&& !ExoIndustryInternal::MachineAcceptsIngredient(*RealAsm, TEXT("servo_drive"))
				&& ExoIndustryInternal::MachineAcceptsIngredient(*RealAdv, TEXT("servo_drive"));
			bool bRealAdvRuns = false;
			if (RealAdv)
			{
				FExoStructure S2;
				const int32 Adv = AddMachineBlock(S2, TEXT("assembler_advanced"));
				FExoStructure& S2Ref = S2;
				if (const FExoBlockDef* D = ExoIndustryInternal::FindBlockDef(FName(TEXT("assembler_advanced"))))
				{
					S2Ref.Blocks[Adv].InputItems.SetNum(FMath::Max(S2Ref.Blocks[Adv].InputItems.Num(), D->InputSlots));
					S2Ref.Blocks[Adv].OutputItems.SetNum(FMath::Max(S2Ref.Blocks[Adv].OutputItems.Num(), D->OutputSlots));
				}
				PutInput(S2, Adv, 0, TEXT("steel_plate"), 2);
				PutInput(S2, Adv, 1, TEXT("cobalt_ingot"), 1);
				PutInput(S2, Adv, 2, TEXT("metal_grid"), 1);
				AddQueue(S2, Adv, TEXT("asm_composite_plate"), 1);
				RunTicks(S2, 100, 0.1f, true);
				bRealAdvRuns = OutCount(S2, Adv, TEXT("composite_plate")) == 1 && S2.Blocks[Adv].Queue.Num() == 0;
			}
			T.Check(bRefinerRejected && bRealDefs && bRealAdvRuns,
				TEXT("advanced assembler rejects refiner recipes; real defs assembler 60 W / assembler_advanced 120 W (12/6 slots) and crafts asm_composite_plate"));
		}
	}
}
