#include "Trees/ExoTreeMaterials.h"

#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInterface.h"

namespace
{
	struct FCalmSlot
	{
		const TCHAR* SlotName;
		const TCHAR* MaterialPath;
	};

	const FCalmSlot GCalmSlots[] = {
		{ TEXT("Tileable"), TEXT("/Game/Trees/MI_Alder_Tileable_Calm.MI_Alder_Tileable_Calm") },
		{ TEXT("Decoration"), TEXT("/Game/Trees/MI_Alder_Decoration_Calm.MI_Alder_Decoration_Calm") },
		{ TEXT("TwoSided"), TEXT("/Game/Trees/MI_Alder_TwoSided_Calm.MI_Alder_TwoSided_Calm") },
		{ TEXT("TwoSided_Sapling"), TEXT("/Game/Trees/MI_Alder_Sapling_Calm.MI_Alder_Sapling_Calm") },
	};

	UMaterialInterface* LoadCalmMaterial(const TCHAR* Path, TSet<FString>& FailedCache)
	{
		const FString Key(Path);
		if (FailedCache.Contains(Key))
		{
			return nullptr;
		}
		UMaterialInterface* Mat = LoadObject<UMaterialInterface>(nullptr, Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!Mat)
		{
			FailedCache.Add(Key);
		}
		return Mat;
	}
}

void ExoTreeMaterials::ApplyCalmOverrides(UStaticMeshComponent* Comp)
{
	if (!Comp || !Comp->GetStaticMesh())
	{
		return;
	}
	static TSet<FString> FailedCache;
	const TArray<FName> SlotNames = Comp->GetMaterialSlotNames();
	for (const FCalmSlot& Slot : GCalmSlots)
	{
		const FName SlotFName(Slot.SlotName);
		const int32 Index = SlotNames.IndexOfByKey(SlotFName);
		if (Index == INDEX_NONE)
		{
			continue;
		}
		if (UMaterialInterface* Mat = LoadCalmMaterial(Slot.MaterialPath, FailedCache))
		{
			Comp->SetMaterial(Index, Mat);
		}
	}
}
