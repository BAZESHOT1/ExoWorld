#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Geology/ExoMaterialTypes.h"
#include "ExoMaterialDataAsset.generated.h"

/**
 * One material definition as a Primary Data Asset. Put DA_<Key> assets under
 * /Game/Data/Materials; the registry loads them at world startup and overrides
 * the built-in defaults (which keep the project fully functional without assets).
 */
UCLASS(BlueprintType)
class EXOWORLD_API UExoMaterialDataAsset : public UPrimaryDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Material")
	FExoMaterialDef Material;

	virtual FPrimaryAssetId GetPrimaryAssetId() const override
	{
		return FPrimaryAssetId(TEXT("ExoMaterial"), GetFName());
	}
};
