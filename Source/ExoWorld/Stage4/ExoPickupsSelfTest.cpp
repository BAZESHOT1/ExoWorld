// ExoWorld Stage 5.5 (Agent PICKUPS) — self-tests for the chunk pickup assets + visual mapping (no world needed).
#include "Stage4/ExoPickupsSelfTest.h"
#include "Stage4/ExoItemPickupActor.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoPickupRules.h"

#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"

namespace
{
	void Check(bool bCond, const FString& Label, TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		(bCond ? OutPass : OutFail).Add(Label);
	}
}

void ExoPickups::SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
{
	const TCHAR* const ChunkIds[] = {
		TEXT("soil"), TEXT("sand"), TEXT("stone"),
		TEXT("iron_ore"), TEXT("copper_ore"), TEXT("gold_ore"), TEXT("silver_ore"),
		TEXT("uranium_ore"), TEXT("cobalt_ore"), TEXT("philonite_ore"),
	};

	// 1) every mining material resolves to its /Game/Pickups/Meshes/SM_Chunk_<id> asset and the asset loads
	int32 ChunkOk = 0;
	int32 ChunkLoaded = 0;
	FString BadChunks;
	for (const TCHAR* Id : ChunkIds)
	{
		const FName ItemId(Id);
		bool bCube = true;
		const FString Path = AExoItemPickupActor::ResolveVisualPath(ItemId, bCube);
		const FString Want = FString::Printf(TEXT("/Game/Pickups/Meshes/SM_Chunk_%s.SM_Chunk_%s"), Id, Id);
		const bool bPathOk = !bCube && AExoItemPickupActor::HasChunkMesh(ItemId) && Path == Want;
		if (bPathOk)
		{
			++ChunkOk;
		}
		else
		{
			BadChunks += FString::Printf(TEXT(" %s->%s"), Id, *Path);
		}
		UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, *Want, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (Mesh && Mesh->GetStaticMaterials().Num() > 0 && Mesh->GetStaticMaterials()[0].MaterialInterface != nullptr)
		{
			++ChunkLoaded;
		}
		else
		{
			BadChunks += FString::Printf(TEXT(" [missing asset %s]"), *Want);
		}
	}
	Check(ChunkOk == 10 && ChunkLoaded == 10,
		FString::Printf(TEXT("Stage 5.5 pickups: 10 mining materials map to /Game/Pickups/Meshes/SM_Chunk_<id> and the assets load with materials (%d/10 mapped, %d/10 loaded;%s)"), ChunkOk, ChunkLoaded, BadChunks.IsEmpty() ? TEXT(" ok") : *BadChunks),
		OutPass, OutFail);

	// 2) non-mining items: SM_Item_* meshes, component WorldMeshPath and the tinted-cube fallback
	struct FRow { const TCHAR* Id; const TCHAR* Expect; bool bCube; };
	const FRow Rows[] = {
		{ TEXT("wood_log"), TEXT("/Game/Characters/Items/SM_Item_WoodLog.SM_Item_WoodLog"), false },
		{ TEXT("stick"), TEXT("/Game/Characters/Items/SM_Item_Stick.SM_Item_Stick"), false },
		{ TEXT("berries"), TEXT("/Game/Characters/Items/SM_Item_Berries.SM_Item_Berries"), false },
		{ TEXT("iron_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), false },
		{ TEXT("plant_fiber"), TEXT("/Game/Characters/Items/SM_Item_Fiber.SM_Item_Fiber"), false },
		{ TEXT("water_skin"), TEXT("/Game/Characters/Items/SM_Item_WaterSkin.SM_Item_WaterSkin"), false },
		{ TEXT("tool_pickaxe"), TEXT("/Game/Construction/Meshes/SM_Tool_Pickaxe.SM_Tool_Pickaxe"), false },
	};
	int32 RowBad = 0;
	FString RowDetail;
	for (const FRow& Row : Rows)
	{
		bool bCube = !Row.bCube;
		const FString Path = AExoItemPickupActor::ResolveVisualPath(FName(Row.Id), bCube);
		if (bCube != Row.bCube || (!Row.bCube && Path != Row.Expect))
		{
			++RowBad;
			RowDetail += FString::Printf(TEXT(" %s->%s(cube=%d)"), Row.Id, *Path, bCube ? 1 : 0);
		}
	}
	Check(RowBad == 0, FString::Printf(TEXT("Stage 5.5 pickups: SM_Item_* / tool meshes resolved for dropped non-mining items (%d/%d;%s)"), static_cast<int32>(UE_ARRAY_COUNT(Rows)) - RowBad, static_cast<int32>(UE_ARRAY_COUNT(Rows)), RowDetail.IsEmpty() ? TEXT(" ok") : *RowDetail), OutPass, OutFail);

	// 3) components -> registry WorldMeshPath (SM_Comp_<id>)
	ExoItems::EnsureInit();
	int32 CompTotal = 0;
	int32 CompOk = 0;
	for (const FExoItemDef& Def : ExoItems::All())
	{
		if (Def.Category != EExoItemCategory::Component || Def.WorldMeshPath.IsEmpty())
		{
			continue;
		}
		++CompTotal;
		bool bCube = true;
		const FString Path = AExoItemPickupActor::ResolveVisualPath(Def.Id, bCube);
		if (!bCube && Path.StartsWith(Def.WorldMeshPath) && !AExoItemPickupActor::HasChunkMesh(Def.Id))
		{
			++CompOk;
		}
	}
	Check(CompTotal > 0 && CompOk == CompTotal, FString::Printf(TEXT("Stage 5.5 pickups: %d/%d craftable components resolve to their WorldMeshPath (SM_Comp_<id>)"), CompOk, CompTotal), OutPass, OutFail);

	// 4) unknown ids fall back to the tinted cube
	bool bCubeUnknown = false;
	const FString UnknownPath = AExoItemPickupActor::ResolveVisualPath(FName(TEXT("no_such_item_xyz")), bCubeUnknown);
	Check(bCubeUnknown && UnknownPath.IsEmpty(), TEXT("Stage 5.5 pickups: unknown item id falls back to the tinted cube"), OutPass, OutFail);

	// 5) Stage 5.6 manual pickup rule: plain F = single item, LeftShift/RightShift held = take all
	const bool bRulesOk = !ExoPickups::ShouldPickupAll(false) && ExoPickups::ShouldPickupAll(true)
		&& !ExoPickups::IsPickupAllModifierHeld(false, false)
		&& ExoPickups::IsPickupAllModifierHeld(true, false)
		&& ExoPickups::IsPickupAllModifierHeld(false, true)
		&& ExoPickups::IsPickupAllModifierHeld(true, true);
	Check(bRulesOk, TEXT("Stage 5.6 pickups: F (no Shift) takes one item, Shift+F (LeftShift or RightShift) takes all"), OutPass, OutFail);
}
