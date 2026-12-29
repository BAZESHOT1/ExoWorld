#include "Vegetation/ExoVegetationWorldActor.h"

#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Core/ExoLog.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "UnrealEngine.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Paths.h"
#include "Vegetation/ExoVegetationRenderLibrary.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Vegetation/ExoVegPerf.h"
#include "Vegetation/ExoWindSubsystem.h"

/**
 * Implementation notes (Stage 4, Agent LF — see STAGE_4_VEGETATION.md):
 *  - Grass + shrub/small-plant species use the Light Foliage pack mapping table in
 *    FExoVegetationRenderLibrary (GetLightFoliageEntries). One HISM component per (species, mapping
 *    entry, detailed/low) is created lazily and lives until InitializeVisuals()/actor destruction.
 *  - Old trees are disabled: AddTreeVisuals is a no-op and tree species have no mapping entries.
 *  - Materials: every slot of a Light Foliage mesh is overridden with the derived MI under
 *    /Game/Vegetation/LF (MI_LF_<source>) built from the pack master by
 *    Scripts/vegetation/build_light_foliage_assets.py. Near components use MI_LF_* (SimpleGrassWind
 *    WPO driven by WindPower/WindSpeed MIDs registered with UExoWindSubsystem); the far ring (low
 *    component) uses MI_LF_*_Far (no SSS, static WPO). When a derived MI is missing the pack's own
 *    material stays on the mesh (quiet fallback).
 *  - Batched insertion: AddGrassBatch / AddShrubBatch group the chunk's transforms per component and
 *    issue one HISM AddInstances call per group (Stage 4 hitch fix); handles are appended to the
 *    mirror table in the same order, so per-instance removal (dig refresh, flooding) stays O(1).
 *  - Handles are opaque monotonic uint64 values. For every component, IndexToHandle[i] is the handle
 *    of HISM instance i, and Handles[handle] caches (component, index). Remove = HISM swap-remove
 *    mirrored on the tables (UE 5.9 HISM always swap-removes, see RemoveVisual).
 */

namespace
{
	/** Component lookup key: species (high bits) | resolved entry index | low flag. */
	FORCEINLINE uint32 MakeComponentKey(EVegetationSpecies Species, int32 EntryIndex, bool bLow)
	{
		return (static_cast<uint32>(Species) << 16) | (static_cast<uint32>(EntryIndex) << 1) | (bLow ? 1u : 0u);
	}

	/** Resolution cache key: species (high bits) | requested variant | low flag. */
	FORCEINLINE uint32 MakeResolveKey(EVegetationSpecies Species, uint8 Variant, bool bLow)
	{
		return (static_cast<uint32>(Species) << 16) | (static_cast<uint32>(Variant) << 1) | (bLow ? 1u : 0u);
	}

	/** Transform of one instance: ground offset along world Z + mapping entry scale. */
	FORCEINLINE FTransform MakeInstanceTransform(const FTransform& BaseTransform, float GroundOffsetCm, float EntryScale)
	{
		const FVector InstanceLocation = BaseTransform.GetLocation() + FVector(0.0, 0.0, static_cast<double>(GroundOffsetCm));
		return FTransform(BaseTransform.GetRotation(), InstanceLocation, BaseTransform.GetScale3D() * static_cast<double>(EntryScale));
	}

	// ============================================================================ Stage 5.7 OPT-VEG cvars
	// All of them accept -1 = auto (derive from the active quality preset, see Vegetation/ExoVegPerf.h) and an
	// explicit value >= 0 that wins over the preset table.

	/** Shrub dynamic shadow casting (VSM). Auto table: Low 0, Medium 0, High 0, Ultra 1. */
	TAutoConsoleVariable<int32> CVarExoVegShrubShadows(
		TEXT("Exo.Veg.ShrubShadows"),
		-1,
		TEXT("Stage 5.7 OPT-VEG: 1 = shrub instances cast dynamic shadows (VSM); 0 = no shrub shadows. ")
		TEXT("-1 = auto from quality preset (Low 0, Medium 0, High 0, Ultra 1). Grass never casts shadows; ")
		TEXT("grass and shrubs never feed Lumen cards / distance fields / ray tracing."),
		ECVF_Default);
	const int32 GShrubShadowsAuto[4] = { 0, 0, 0, 1 };

	/** Camera distance (cm) beyond which grass/shrub wind WPO is not evaluated. Auto: Low 1700, Medium 2600, High 3400, Ultra 4200. */
	TAutoConsoleVariable<float> CVarExoVegWPOCullCm(
		TEXT("Exo.Veg.WPO.CullCm"),
		-1.0f,
		TEXT("Stage 5.7 OPT-VEG: camera distance in cm beyond which grass/shrub World Position Offset (wind) is disabled ")
		TEXT("(0 = never disable WPO). Clamped to 92% of the component's own cull distance. ")
		TEXT("-1 = auto from quality preset (Low 1700, Medium 2600, High 3400, Ultra 4200)."),
		ECVF_Default);
	const float GWPOCullAutoCm[4] = { 1700.0f, 2600.0f, 3400.0f, 4200.0f };

	/** WPO velocity output into the separate velocity pass (RenderVelocities). Default 0 = skip. */
	TAutoConsoleVariable<int32> CVarExoVegWPOVelocity(
		TEXT("Exo.Veg.WPO.Velocity"),
		0,
		TEXT("Stage 5.7 OPT-VEG: 1 = grass/shrub wind WPO writes velocity (renders into the velocity pass, old behaviour); ")
		TEXT("0 = WPO does not output velocity so static-position grass/shrub HISM instances skip the velocity pass (default; ")
		TEXT("wind sway then has no motion vectors - only visibly relevant for strong wind / TSR)."),
		ECVF_Default);

	/** Multiplier on all grass/shrub HISM cull distances (1.0 = legacy per-quality distances). */
	TAutoConsoleVariable<float> CVarExoVegCullScale(
		TEXT("Exo.Veg.CullScale"),
		1.0f,
		TEXT("Stage 5.7 OPT-VEG: multiplies every grass/shrub HISM cull distance (clamped 0.25..2.0, default 1.0 = current ")
		TEXT("per-quality distances: Low G 12/28 m S 30/80 m, Medium G 16/38 m S 36/95 m, High G 19/55 m S 42/110 m, Ultra G 24/60 m S 48/120 m)."),
		ECVF_Default);
}

AExoVegetationWorldActor::AExoVegetationWorldActor()
{
	// Pure visual owner: never ticks, never replicates (visuals are rebuilt locally and deterministically
	// on server and clients), never blocks gameplay traces.
	PrimaryActorTick.bCanEverTick = false;
	PrimaryActorTick.bStartWithTickEnabled = false;
	bReplicates = false;
	SetCanBeDamaged(false);
	SetActorEnableCollision(false);

	// Scene root only. HISM components are attached lazily in EnsureComponent(). The actor lives at the
	// world origin, so world-space instance transforms are numerically identical to component-local ones.
	// Stage 5.7 OPT-VEG: Static mobility (root + HISM, same pattern as AExoTreeWorldActor) — runtime instance
	// add/remove/transform updates are per-instance data and do not need Movable; Static keeps the proxies out of
	// the dynamic-transform / velocity relevance path. The actor is never moved.
	USceneComponent* SceneRoot = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SceneRoot->SetMobility(EComponentMobility::Static);
	SceneRoot->SetRelativeLocation(FVector::ZeroVector);
	RootComponent = SceneRoot;
}

int32 AExoVegetationWorldActor::InitializeVisuals()
{
	// Full reset: destroys old HISM components and drops every handle (previously returned handles
	// become invalid; the handle counter keeps running so stale handles can never alias new instances).
	DestroyAllComponents();
	ResolvedEntryCache.Reset();
	FailedMeshPaths.Reset();
	FailedMaterialPaths.Reset();
	LoggedMaterialKinds.Reset();
	bVisualsInitialized = true;
	NumSpeciesWithDetailedMesh = 0;

	// Keep the manifest library loaded for the shared species keys / fallback documentation.
	FExoVegetationRenderLibrary::EnsureLoaded();

	const int32 NumSpecies = FExoVegetationSpeciesRegistry::Num();
	int32 SpeciesWithMesh = 0;
	int32 TotalVariants = 0;

	for (int32 Index = 0; Index < NumSpecies; ++Index)
	{
		const EVegetationSpecies Species = static_cast<EVegetationSpecies>(Index);
		if (FExoVegetationSpeciesRegistry::IsTree(Species))
		{
			continue; // Stage 4: old trees disabled (Agent ALDER owns the new Black Alder tree system)
		}
		const TArray<ExoLightFoliage::FEntry> Entries = FExoVegetationRenderLibrary::GetLightFoliageEntries(Species);
		bool bSpeciesHasMesh = false;
		for (const ExoLightFoliage::FEntry& Entry : Entries)
		{
			const FString MeshPath = FExoVegetationRenderLibrary::GetLightFoliageMeshPath(Entry);
			if (!MeshPath.IsEmpty() && LoadMeshCached(MeshPath) != nullptr)
			{
				bSpeciesHasMesh = true;
				++TotalVariants;
			}
			else
			{
				UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: Light Foliage mesh '%s' for species '%s' is missing."), *MeshPath, *FExoVegetationRenderLibrary::GetSpeciesKey(Species));
			}
		}
		if (bSpeciesHasMesh)
		{
			++SpeciesWithMesh;
		}
	}

	NumSpeciesWithDetailedMesh = SpeciesWithMesh;
	UE_LOG(LogExoWorld, Log, TEXT("AExoVegetationWorldActor: Stage 4 Light Foliage visuals initialized at %s | %d/7 grass+shrub species with loadable pack meshes (%d mesh entries) | old trees disabled | lod cm: shrubs %.0f/%.0f, grass %.0f/%.0f."),
		*GetName(), SpeciesWithMesh, TotalVariants,
		Lods.ShrubDetailedCm, Lods.ShrubFarCm, Lods.GrassDetailedCm, Lods.GrassFarCm);

	return SpeciesWithMesh;
}

void AExoVegetationWorldActor::AddTreeVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles)
{
	// Stage 4 (Agent LF): the old tree layer is removed from this system. Trees are handled by the new
	// Black Alder tree system (Agent ALDER); never add old tree visuals here.
	(void)PlantId; (void)Species; (void)Variant; (void)BaseTransform; (void)OutVisualHandles;
}

void AExoVegetationWorldActor::AddShrubVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles)
{
	AddVisualPair(EVegetationKind::Shrub, PlantId, Species, Variant, BaseTransform, OutVisualHandles);
}

void AExoVegetationWorldActor::AddGrassVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles)
{
	AddVisualPair(EVegetationKind::Grass, PlantId, Species, Variant, BaseTransform, OutVisualHandles);
}

void AExoVegetationWorldActor::AddVisualPair(EVegetationKind ExpectedKind, uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles)
{
	if (!bVisualsInitialized)
	{
		InitializeVisuals();
	}

	const double StartSeconds = FPlatformTime::Seconds();

	const int32 SpeciesIndex = static_cast<int32>(Species);
	if (SpeciesIndex >= 0 && SpeciesIndex < FExoVegetationSpeciesRegistry::Num())
	{
		if (FExoVegetationSpeciesRegistry::GetKind(Species) != ExpectedKind)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: Add*Visuals called for species %d with the wrong category (expected kind %d); ignored."), SpeciesIndex, static_cast<int32>(ExpectedKind));
		}
		else
		{
			// Handles are APPENDED to OutVisualHandles (never cleared): the subsystem accumulates all
			// handles of a chunk in one array. Order per call: detailed first (if any), then low (if any).
			const uint64 DetailedHandle = AddInstanceInternal(PlantId, Species, Variant, /*bLow*/ false, BaseTransform);
			if (DetailedHandle != 0)
			{
				OutVisualHandles.Add(DetailedHandle);
			}

			const uint64 LowHandle = AddInstanceInternal(PlantId, Species, Variant, /*bLow*/ true, BaseTransform);
			if (LowHandle != 0)
			{
				OutVisualHandles.Add(LowHandle);
			}
		}
	}

	LastAddMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
}

uint64 AExoVegetationWorldActor::AddInstanceInternal(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, bool bLow, const FTransform& BaseTransform)
{
	float GroundOffsetCm = 0.0f;
	float EntryScale = 1.0f;
	const int32 ComponentIndex = EnsureComponent(Species, Variant, bLow, GroundOffsetCm, EntryScale);
	if (ComponentIndex == INDEX_NONE || !VisualComponents.IsValidIndex(ComponentIndex))
	{
		return 0;
	}

	FVisualComponent& Record = VisualComponents[ComponentIndex];
	UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
	if (Comp == nullptr)
	{
		return 0;
	}

	const FTransform InstanceTransform = MakeInstanceTransform(BaseTransform, GroundOffsetCm, EntryScale);

	// bWorldSpace = true: HISM converts against the component transform (root is at the world origin,
	// this simply stays correct if the actor is ever moved).
	const int32 InstanceIndex = Comp->AddInstance(InstanceTransform, /*bWorldSpace*/ true);
	if (InstanceIndex == INDEX_NONE)
	{
		return 0;
	}

	if (InstanceIndex != Record.IndexToHandle.Num())
	{
		// AddInstance always appends (index == PerInstanceSMData.Num()), so this means the mirror is out
		// of sync (never expected). Undo the add instead of corrupting the handle table.
		UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: HISM instance index mismatch (engine %d, table %d); instance dropped."), InstanceIndex, Record.IndexToHandle.Num());
		Comp->RemoveInstance(InstanceIndex);
		return 0;
	}

	const uint64 Handle = NextHandle++;
	FHandleRecord& HandleRecord = Handles.Add(Handle);
	HandleRecord.ComponentIndex = ComponentIndex;
	HandleRecord.InstanceIndex = InstanceIndex;
	HandleRecord.PlantId = PlantId;
	HandleRecord.Kind = Record.Kind;
	HandleRecord.bLow = Record.bLow;
	Record.IndexToHandle.Add(Handle);
	return Handle;
}

void AExoVegetationWorldActor::AddGrassBatch(const TArray<FExoVegetationVisualItem>& Items, TArray<uint64>& OutDetailed, TArray<uint64>& OutLow)
{
	AddVisualBatch(EVegetationKind::Grass, Items, &OutDetailed, &OutLow, nullptr);
}

void AExoVegetationWorldActor::AddShrubBatch(const TArray<FExoVegetationVisualItem>& Items, TArray<TArray<uint64>>& OutHandlesPerItem)
{
	AddVisualBatch(EVegetationKind::Shrub, Items, nullptr, nullptr, &OutHandlesPerItem);
}

void AExoVegetationWorldActor::AddVisualBatch(EVegetationKind ExpectedKind, const TArray<FExoVegetationVisualItem>& Items, TArray<uint64>* OutDetailedOrNull, TArray<uint64>* OutLowOrNull, TArray<TArray<uint64>>* OutHandlesPerItemOrNull)
{
	if (!bVisualsInitialized)
	{
		InitializeVisuals();
	}
	const double StartSeconds = FPlatformTime::Seconds();
	const int32 Num = Items.Num();
	if (OutDetailedOrNull)
	{
		OutDetailedOrNull->Reset();
		OutDetailedOrNull->SetNumZeroed(Num);
	}
	if (OutLowOrNull)
	{
		OutLowOrNull->Reset();
		OutLowOrNull->SetNumZeroed(Num);
	}
	if (OutHandlesPerItemOrNull)
	{
		OutHandlesPerItemOrNull->Reset();
		OutHandlesPerItemOrNull->SetNum(Num);
	}
	if (Num == 0)
	{
		return;
	}

	struct FItemResolved
	{
		int32 ComponentIndex = INDEX_NONE;
		FTransform Transform = FTransform::Identity;
	};
	TArray<FItemResolved> DetailedItems;
	TArray<FItemResolved> LowItems;
	DetailedItems.SetNum(Num);
	LowItems.SetNum(Num);
	TMap<int32, TArray<int32>> DetailedGroups;
	TMap<int32, TArray<int32>> LowGroups;

	for (int32 Index = 0; Index < Num; ++Index)
	{
		const FExoVegetationVisualItem& Item = Items[Index];
		const int32 SpeciesIndex = static_cast<int32>(Item.Species);
		if (SpeciesIndex < 0 || SpeciesIndex >= FExoVegetationSpeciesRegistry::Num()
			|| FExoVegetationSpeciesRegistry::GetKind(Item.Species) != ExpectedKind)
		{
			continue;
		}
		// Detailed (bLow=false) and far ring (bLow=true).
		for (int32 Lod = 0; Lod < 2; ++Lod)
		{
			const bool bLow = Lod == 1;
			float GroundOffsetCm = 0.0f;
			float EntryScale = 1.0f;
			const int32 ComponentIndex = EnsureComponent(Item.Species, Item.Variant, bLow, GroundOffsetCm, EntryScale);
			if (ComponentIndex == INDEX_NONE)
			{
				continue;
			}
			FItemResolved& Resolved = bLow ? LowItems[Index] : DetailedItems[Index];
			Resolved.ComponentIndex = ComponentIndex;
			Resolved.Transform = MakeInstanceTransform(Item.Transform, GroundOffsetCm, EntryScale);
			(bLow ? LowGroups : DetailedGroups).FindOrAdd(ComponentIndex).Add(Index);
		}
	}

	auto FlushGroups = [this, &Items, Num](TMap<int32, TArray<int32>>& Groups, const TArray<FItemResolved>& Resolved) -> TArray<uint64>
	{
		TArray<uint64> HandlePerItem;
		HandlePerItem.SetNumZeroed(Num);
		TArray<FTransform> Transforms;
		for (auto& Pair : Groups)
		{
			const int32 ComponentIndex = Pair.Key;
			const TArray<int32>& ItemIndices = Pair.Value;
			if (!VisualComponents.IsValidIndex(ComponentIndex) || ItemIndices.Num() == 0)
			{
				continue;
			}
			FVisualComponent& Record = VisualComponents[ComponentIndex];
			UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
			if (Comp == nullptr)
			{
				continue;
			}
			Transforms.Reset();
			Transforms.Reserve(ItemIndices.Num());
			for (const int32 ItemIndex : ItemIndices)
			{
				Transforms.Add(Resolved[ItemIndex].Transform);
			}
			const int32 StartIndex = Comp->GetInstanceCount();
			if (StartIndex != Record.IndexToHandle.Num())
			{
				UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: handle mirror out of sync before batch add (engine %d, table %d); component skipped."), StartIndex, Record.IndexToHandle.Num());
				continue;
			}

			// Stage 5.5 spawn-in growth: instances added inside (effective far cull + GrowthLeadCm) of the view
			// focus are inserted tiny at their base (2-42 % scale) and grow to full size over the next ~1.3 s;
			// instances farther away are beyond the cull distance (invisible) and are inserted at full size.
			TArray<float> StartScales;
			bool bAnyGrowth = false;
			StartScales.SetNumZeroed(ItemIndices.Num());
			if (bSpawnAnimEnabled)
			{
				for (int32 k = 0; k < ItemIndices.Num(); ++k)
				{
					const FVector Loc = Transforms[k].GetLocation();
					const float Dist = static_cast<float>(FVector::Dist2D(Loc, GrowthFocusCm));
					const float S = ComputeSpawnStartScale(Record.Kind, Dist);
					StartScales[k] = S;
					if (S < 0.999f)
					{
						Transforms[k].SetScale3D(Transforms[k].GetScale3D() * static_cast<double>(S));
						bAnyGrowth = true;
					}
				}
			}

			// ONE engine call per (species, variant, LOD) group instead of one AddInstance per plant.
			// The first frame never shows a growing instance at full size: the inserted transforms are the
			// start (tiny) transforms; the full-size targets are kept in Record.Growing.
			TArray<FTransform> FullTransforms;
			const TArray<FTransform>* TargetTransforms = &Transforms;
			if (bAnyGrowth)
			{
				// Reconstruct the full-size transforms (Transforms currently holds start transforms for growing items).
				FullTransforms = Transforms;
				for (int32 k = 0; k < ItemIndices.Num(); ++k)
				{
					const float S = StartScales[k];
					if (S < 0.999f && S > KINDA_SMALL_NUMBER)
					{
						FullTransforms[k].SetScale3D(FullTransforms[k].GetScale3D() / static_cast<double>(S));
					}
				}
			}
			Comp->AddInstances(*TargetTransforms, /*bShouldReturnIndices*/ false, /*bWorldSpace*/ true);
			const int32 NewCount = Comp->GetInstanceCount();
			const int32 Added = FMath::Clamp(NewCount - StartIndex, 0, ItemIndices.Num());
			if (Added != Transforms.Num())
			{
				UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: HISM AddInstances added %d of %d instances; mirror kept aligned."), Added, Transforms.Num());
			}
			Record.IndexToHandle.Reserve(Record.IndexToHandle.Num() + Added);
			for (int32 k = 0; k < Added; ++k)
			{
				const int32 ItemIndex = ItemIndices[k];
				const uint64 Handle = NextHandle++;
				FHandleRecord& HandleRecord = Handles.Add(Handle);
				HandleRecord.ComponentIndex = ComponentIndex;
				HandleRecord.InstanceIndex = StartIndex + k;
				HandleRecord.PlantId = Items[ItemIndex].PlantId;
				HandleRecord.Kind = Record.Kind;
				HandleRecord.bLow = Record.bLow;
				Record.IndexToHandle.Add(Handle);
				HandlePerItem[ItemIndex] = Handle;

				if (bAnyGrowth && StartScales[k] < 0.999f)
				{
					const uint64 Seed = Items[ItemIndex].PlantId;
					uint64 H = Seed ^ (Seed >> 33);
					H *= 0xff51afd7ed558ccdULL;
					H ^= H >> 33;
					FVisualComponent::FGrowthInstance G;
					G.InstanceIndex = StartIndex + k;
					G.FullTransform = FullTransforms[k];
					G.StartClock = GrowthClock;
					G.Delay = 0.35f * static_cast<float>(H & 0xFFFFu) / 65535.0f;
					G.Duration = 0.65f + 0.30f * static_cast<float>((H >> 16) & 0xFFFFu) / 65535.0f;
					G.StartScale = StartScales[k];
					G.bFinished = false;
					Record.Growing.Add(G);
					++SpawnAnimatedTotal;
				}
			}
			if (bAnyGrowth)
			{
				Record.bGrowthDirty = true;
			}
			if (ExoStreamLogEnabled())
			{
				for (int32 k = 0; k < Added; ++k)
				{
					++GrowLogAdded;
					const float S = bSpawnAnimEnabled ? StartScales[k] : 1.0f;
					if (S < 0.999f)
					{
						++GrowLogGrow;
						GrowLogMinStart = FMath::Min(GrowLogMinStart, S);
						GrowLogMaxStart = FMath::Max(GrowLogMaxStart, S);
					}
					else
					{
						++GrowLogFull;
					}
				}
			}
		}
		return HandlePerItem;
	};

	const TArray<uint64> DetailedHandles = FlushGroups(DetailedGroups, DetailedItems);
	const TArray<uint64> LowHandles = FlushGroups(LowGroups, LowItems);

	for (int32 Index = 0; Index < Num; ++Index)
	{
		if (OutDetailedOrNull)
		{
			(*OutDetailedOrNull)[Index] = DetailedHandles[Index];
		}
		if (OutLowOrNull)
		{
			(*OutLowOrNull)[Index] = LowHandles[Index];
		}
		if (OutHandlesPerItemOrNull)
		{
			TArray<uint64>& List = (*OutHandlesPerItemOrNull)[Index];
			if (DetailedHandles[Index] != 0)
			{
				List.Add(DetailedHandles[Index]);
			}
			if (LowHandles[Index] != 0)
			{
				List.Add(LowHandles[Index]);
			}
		}
	}

	LastAddMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
}

int32 AExoVegetationWorldActor::ResolveEntryIndex(EVegetationSpecies Species, uint8 Variant, bool bLow) const
{
	const uint32 ResolveKey = MakeResolveKey(Species, Variant, bLow);
	if (const int32* Cached = ResolvedEntryCache.Find(ResolveKey))
	{
		return *Cached;
	}

	int32 Resolved = INDEX_NONE;
	const TArray<ExoLightFoliage::FEntry> Entries = FExoVegetationRenderLibrary::GetLightFoliageEntries(Species);
	if (Entries.Num() > 0)
	{
		// Stage 4: grass/shrub species are mapped to Light Foliage pack meshes. Variant indices are
		// clamped (GrassMeadow variant 4 = decorative flowers; other species clamp to their last entry).
		Resolved = FMath::Clamp(static_cast<int32>(Variant), 0, Entries.Num() - 1);
	}

	ResolvedEntryCache.Add(ResolveKey, Resolved);
	return Resolved;
}

UStaticMesh* AExoVegetationWorldActor::LoadMeshCached(const FString& MeshPath)
{
	if (MeshPath.IsEmpty() || FailedMeshPaths.Contains(MeshPath))
	{
		return nullptr;
	}
	UStaticMesh* Mesh = FExoVegetationRenderLibrary::LoadMesh(MeshPath);
	if (Mesh == nullptr)
	{
		FailedMeshPaths.Add(MeshPath);
		UE_LOG(LogExoWorld, Verbose, TEXT("AExoVegetationWorldActor: vegetation mesh '%s' is missing; instances for it are skipped."), *MeshPath);
	}
	return Mesh;
}

UMaterialInterface* AExoVegetationWorldActor::LoadMaterialCached(const FString& MaterialPath)
{
	if (MaterialPath.IsEmpty() || FailedMaterialPaths.Contains(MaterialPath))
	{
		return nullptr;
	}
	if (TObjectPtr<UMaterialInterface>* Cached = MaterialCache.Find(MaterialPath))
	{
		return Cached->Get();
	}
	UMaterialInterface* Mat = LoadObject<UMaterialInterface>(nullptr, *MaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (Mat == nullptr)
	{
		FailedMaterialPaths.Add(MaterialPath);
		return nullptr;
	}
	MaterialCache.Add(MaterialPath, Mat);
	return Mat;
}

int32 AExoVegetationWorldActor::EnsureComponent(EVegetationSpecies Species, uint8 Variant, bool bLow, float& OutGroundOffsetCm, float& OutScale)
{
	OutGroundOffsetCm = 0.0f;
	OutScale = 1.0f;

	const int32 EntryIndex = ResolveEntryIndex(Species, Variant, bLow);
	if (EntryIndex == INDEX_NONE)
	{
		return INDEX_NONE; // tree species / unmapped species: nothing to render here
	}

	const TArray<ExoLightFoliage::FEntry> Entries = FExoVegetationRenderLibrary::GetLightFoliageEntries(Species);
	if (!Entries.IsValidIndex(EntryIndex))
	{
		return INDEX_NONE;
	}
	const ExoLightFoliage::FEntry& Entry = Entries[EntryIndex];
	OutGroundOffsetCm = Entry.GroundOffsetCm;
	OutScale = Entry.EntryScale;

	const uint32 LookupKey = MakeComponentKey(Species, EntryIndex, bLow);
	if (const int32* Existing = ComponentLookup.Find(LookupKey))
	{
		if (VisualComponents.IsValidIndex(*Existing) && VisualComponents[*Existing].Component != nullptr)
		{
			return *Existing;
		}
	}

	if (GetWorld() == nullptr)
	{
		return INDEX_NONE; // actor is not in a world (no scene to register a component in)
	}

	const FString MeshPath = FExoVegetationRenderLibrary::GetLightFoliageMeshPath(Entry);
	UStaticMesh* Mesh = LoadMeshCached(MeshPath);
	if (Mesh == nullptr)
	{
		return INDEX_NONE; // asset missing: add nothing, never crash
	}

	const EVegetationKind Kind = FExoVegetationSpeciesRegistry::GetKind(Species);
	const bool bGrass = Kind == EVegetationKind::Grass;

	// Stage 5.7 OPT-VEG: resolve the perf cvars (shadow casting, WPO cull distance, WPO velocity, cull scale) from
	// the console variables / quality preset before the new component is created, so the proxy bakes the final
	// values at registration (non-Nanite proxies only read WorldPositionOffsetDisableDistance / WPO velocity then).
	ApplyPerfSettings(false);

	UHierarchicalInstancedStaticMeshComponent* Comp = NewObject<UHierarchicalInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
	if (Comp == nullptr)
	{
		return INDEX_NONE;
	}

	// Stage 5.7 OPT-VEG: Static mobility (root is Static too). Instance add/remove/growth updates only touch
	// per-instance data, exactly like the Static Black Alder HISM components. Static + no WPO velocity output
	// means the proxies are not considered dynamic by the renderer (no velocity-pass draw, no dynamic-transform
	// caching cost).
	Comp->SetMobility(EComponentMobility::Static);
	if (RootComponent != nullptr)
	{
		Comp->SetupAttachment(RootComponent);
	}
	Comp->SetStaticMesh(Mesh);

	// Visual-only: no collision, no overlaps, no navigation, no decals, no occluder.
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->bDisableCollision = true; // ISM never creates a physics state / body when this is set
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetReceivesDecals(false);
	Comp->bUseAsOccluder = false;

	// Stage 5.7 OPT-VEG visibility flags:
	//  - Grass is cheap ground cover: never casts shadows, never feeds Lumen cards / distance fields / ray tracing.
	//  - Shrubs cast dynamic shadows only when Exo.Veg.ShrubShadows resolves to 1 (default: off for Low/Medium/High,
	//    on for Ultra): thousands of tiny shadow casters cost VSM pages for shadows that are barely visible.
	//  - Shrubs also stay out of Lumen surface-cache cards, distance fields and ray tracing (thousands of small
	//    instances with negligible indirect contribution; the terrain / trees / sun carry the indirect lighting).
	Comp->SetCastShadow(!bGrass && AppliedShrubShadows != 0);
	Comp->bCastDynamicShadow = !bGrass && AppliedShrubShadows != 0;
	Comp->bAffectDistanceFieldLighting = false;
	Comp->bVisibleInRayTracing = false;
	Comp->bAffectDynamicIndirectLighting = false;

	// Stage 5.7 OPT-VEG: wind WPO does not write velocity by default (Exo.Veg.WPO.Velocity 0): the primitive then
	// sets bHasWorldPositionOffsetVelocity = false, so it is not rendered into the separate velocity pass.
	Comp->bWorldPositionOffsetWritesVelocity = AppliedWPOVelocity != 0;

	// Instance thinning is decided by the subsystem (density filter); the engine must not drop instances
	// behind our back or the handle mirror would not match PerInstanceSMData.
	Comp->bEnableDensityScaling = false;

	// Stage 4 (Agent LF): derived Light Foliage material instances per mesh slot.
	// Near ring: MI_LF_<source> (pack master, SimpleGrassWind WPO, animated through wind MIDs below).
	// Far ring (bLow): MI_LF_<source>_Far (no SSS, static WPO).
	int32 DerivedSlots = 0;
	const TArray<FStaticMaterial>& StaticMats = Mesh->GetStaticMaterials();
	for (int32 SlotIndex = 0; SlotIndex < StaticMats.Num(); ++SlotIndex)
	{
		UMaterialInterface* DefaultMat = StaticMats[SlotIndex].MaterialInterface;
		if (DefaultMat == nullptr)
		{
			continue;
		}
		const FString SourceName = DefaultMat->GetName();
		const FString DerivedPath = FExoVegetationRenderLibrary::GetLightFoliageMaterialPath(SourceName, Entry.bDryGrass, bLow);
		if (DerivedPath.IsEmpty())
		{
			continue;
		}
		if (UMaterialInterface* Derived = LoadMaterialCached(DerivedPath))
		{
			Comp->SetMaterial(SlotIndex, Derived);
			++DerivedSlots;
		}
	}
	if (DerivedSlots == 0)
	{
		// Derived MIs missing (script not run): keep the pack's own materials (quiet fallback).
		UE_LOG(LogExoWorld, Log, TEXT("AExoVegetationWorldActor: no derived MI found for %s (%s); using pack material slots."),
			Entry.MeshName, bLow ? TEXT("far") : TEXT("near"));
	}

	// Stage 5.7 OPT-VEG: bake the WPO disable distance before registration so the scene proxy picks it up without a
	// post-registration rebuild (non-Nanite / ISM proxies only read it at construction).
	{
		const float DetailEndCm = bGrass ? Lods.GrassDetailedCm : Lods.ShrubDetailedCm;
		const float FarEndCm = bGrass ? Lods.GrassFarCm : Lods.ShrubFarCm;
		const int32 EndCull = FMath::Max(1, FMath::RoundToInt32((bLow ? FarEndCm : DetailEndCm) * FMath::Clamp(AppliedCullScale, 0.02f, 4.0f)));
		Comp->WorldPositionOffsetDisableDistance = ResolveWPODisableDistanceCm(EndCull);
	}

	// Ownership + GC: owned by this actor (removed on DestroyComponent / actor destruction).
	AddInstanceComponent(Comp);
	AddOwnedComponent(Comp);

	Comp->RegisterComponent();
	if (!Comp->IsRegistered())
	{
		UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: failed to register HISM component for species '%s' (mesh '%s')."),
			*FExoVegetationRenderLibrary::GetSpeciesKey(Species), *MeshPath);
		Comp->DestroyComponent();
		return INDEX_NONE;
	}

	FVisualComponent Record;
	Record.Component = Comp;
	Record.Kind = Kind;
	Record.bLow = bLow ? 1 : 0;
	Record.bLightFoliage = true;

	// Stage 4 wind: near foliage components animate through MIDs of the derived MIs. The pack master
	// exposes WindPower / WindSpeed scalar parameters consumed by its SimpleGrassWind WPO branch;
	// UExoWindSubsystem modulates them around the calm per-material base values. The far ring is static.
	if (!bLow)
	{
		if (UExoWindSubsystem* Wind = UExoWindSubsystem::Get(this))
		{
			const int32 NumSlots = Comp->GetNumMaterials();
			for (int32 SlotIndex = 0; SlotIndex < NumSlots; ++SlotIndex)
			{
				UMaterialInterface* Mat = Comp->GetMaterial(SlotIndex);
				if (Mat == nullptr)
				{
					continue;
				}
				const FString MatName = Mat->GetName();
				if (!MatName.StartsWith(TEXT("MI_LF_")))
				{
					continue; // pack fallback material / unknown: no wind parameters
				}
				UMaterialInstanceDynamic* MID = Comp->CreateDynamicMaterialInstance(SlotIndex, Mat);
				if (MID == nullptr)
				{
					continue;
				}
				const float BasePower = MID->K2_GetScalarParameterValue(FName(TEXT("WindPower")));
				const float BaseSpeed = MID->K2_GetScalarParameterValue(FName(TEXT("WindSpeed")));
				Wind->RegisterFoliageMID(MID, BasePower > KINDA_SMALL_NUMBER ? BasePower : 0.10f, BaseSpeed > KINDA_SMALL_NUMBER ? BaseSpeed : 0.35f);
				Record.WindMIDs.Add(MID);
				ActiveMIDs.Add(MID);
			}
		}
	}

	const int32 NewIndex = VisualComponents.Add(MoveTemp(Record));
	ComponentLookup.Add(LookupKey, NewIndex);
	// New components immediately get the current LOD/cull + perf configuration (WPO disable distance, cull scale,
	// shadow flags; the proxy bakes the WPO distance at registration, the setters above already match the cache).
	ApplyPerfToComponent(VisualComponents[NewIndex]);

	const FName KindName = Kind == EVegetationKind::Grass ? FName(TEXT("Grass")) : FName(TEXT("Shrub"));
	if (!LoggedMaterialKinds.Contains(KindName) || LoggedMaterialKinds.Num() < 2)
	{
		if (!LoggedMaterialKinds.Contains(KindName))
		{
			LoggedMaterialKinds.Add(KindName);
			UE_LOG(LogExoWorld, Log, TEXT("AExoVegetationWorldActor: Light Foliage %s '%s' ready (%d derived MI slot(s)%s)."),
				*KindName.ToString(), Entry.MeshName, DerivedSlots, bLow ? TEXT(", far ring: static MI") : TEXT(", near ring: wind MID"));
		}
	}
	return NewIndex;
}

void AExoVegetationWorldActor::RemoveVisual(uint64 VisualHandle)
{
	const FHandleRecord* Found = Handles.Find(VisualHandle);
	if (Found == nullptr)
	{
		return; // unknown, already removed, or from before InitializeVisuals / RemoveAllVisuals
	}

	const int32 ComponentIndex = Found->ComponentIndex;
	const int32 InstanceIndex = Found->InstanceIndex;

	if (!VisualComponents.IsValidIndex(ComponentIndex))
	{
		Handles.Remove(VisualHandle);
		return;
	}

	FVisualComponent& Record = VisualComponents[ComponentIndex];
	UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
	const int32 CountBefore = Record.IndexToHandle.Num();
	if (Comp == nullptr || InstanceIndex < 0 || InstanceIndex >= CountBefore)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: RemoveVisual(%llu) has an invalid instance location (%d of %d); handle dropped."), VisualHandle, InstanceIndex, CountBefore);
		Handles.Remove(VisualHandle);
		return;
	}

	// UE 5.9 semantics: UHierarchicalInstancedStaticMeshComponent::RemoveInstance ->
	// RemoveInstancesInternal -> UInstancedStaticMeshComponent::RemoveInstanceInternal(Index, false,
	// /*bForceRemoveAtSwap*/ true). HISM therefore ALWAYS swap-removes: PerInstanceSMData[num - 1] is
	// moved into InstanceIndex and the array shrinks by one. Mirror that in IndexToHandle/Handles.
	if (!Comp->RemoveInstance(InstanceIndex))
	{
		// Engine rejected the index (PerInstanceSMData invalid). Should be unreachable while the mirror is
		// in sync; keep the tables length-aligned by killing the slot and drop the handle.
		UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: HISM RemoveInstance(%d) failed for handle %llu; slot invalidated."), InstanceIndex, VisualHandle);
		Record.IndexToHandle[InstanceIndex] = 0;
		Handles.Remove(VisualHandle);
		PatchGrowthOnRemove(Record, InstanceIndex, -1);
		return;
	}

	Handles.Remove(VisualHandle);

	const int32 LastIndex = CountBefore - 1;
	// Stage 5.5: keep the spawn-in growth list consistent with the HISM swap-remove (the last instance moved
	// into InstanceIndex; a removed growing instance is dropped).
	PatchGrowthOnRemove(Record, InstanceIndex, InstanceIndex != LastIndex ? LastIndex : -1);
	if (InstanceIndex != LastIndex)
	{
		const uint64 MovedHandle = Record.IndexToHandle[LastIndex];
		Record.IndexToHandle[InstanceIndex] = MovedHandle;
		if (MovedHandle != 0)
		{
			if (FHandleRecord* MovedRecord = Handles.Find(MovedHandle))
			{
				MovedRecord->InstanceIndex = InstanceIndex;
			}
		}
	}
	Record.IndexToHandle.Pop(EAllowShrinking::No); // keep capacity: chunks load/unload repeatedly
}

void AExoVegetationWorldActor::RemoveVisuals(const TArray<uint64>& VisualHandles)
{
	for (const uint64 VisualHandle : VisualHandles)
	{
		RemoveVisual(VisualHandle);
	}
}

void AExoVegetationWorldActor::RemoveAllVisuals()
{
	for (FVisualComponent& Record : VisualComponents)
	{
		if (UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get())
		{
			// Clears PerInstanceSMData, custom data, the HISM cluster tree and render state; the component
			// stays registered and is reused by later Add* calls. NextHandle keeps running.
			Comp->ClearInstances();
		}
		Record.IndexToHandle.Reset();
		Record.Growing.Reset();
		Record.bGrowthDirty = false;
	}
	Handles.Reset();
}

void AExoVegetationWorldActor::SetLodDistances(float TreeDetailedCm, float TreeFarCm, float ShrubDetailedCm, float ShrubFarCm, float GrassDetailedCm, float GrassFarCm)
{
	constexpr float MinDistanceCm = 1.0f;
	constexpr float MaxDistanceCm = 5000000.0f; // 50 km; keeps cull distances far inside int32

	auto Sanitize = [](float DetailedCm, float FarCm, float& OutDetailedCm, float& OutFarCm)
	{
		OutDetailedCm = FMath::Clamp(DetailedCm, MinDistanceCm, MaxDistanceCm - 1.0f);
		OutFarCm = FMath::Clamp(FarCm, OutDetailedCm + 1.0f, MaxDistanceCm);
	};

	Sanitize(TreeDetailedCm, TreeFarCm, Lods.TreeDetailedCm, Lods.TreeFarCm);
	Sanitize(ShrubDetailedCm, ShrubFarCm, Lods.ShrubDetailedCm, Lods.ShrubFarCm);
	Sanitize(GrassDetailedCm, GrassFarCm, Lods.GrassDetailedCm, Lods.GrassFarCm);

	// Re-applies the LOD distances (with the cached cull scale / WPO disable distance) to every component.
	ApplyPerfSettings(true);
}

void AExoVegetationWorldActor::ApplyPerfSettings(bool bForce)
{
	// Stage 5.7 OPT-VEG: resolve cvars -> effective values (negative cvar = auto from the quality preset).
	const int32 ShrubShadows = ExoVegPerf::ResolveAuto(CVarExoVegShrubShadows.GetValueOnGameThread(), GShrubShadowsAuto) != 0 ? 1 : 0;
	const int32 WPOCullCm = FMath::Clamp(FMath::RoundToInt(ExoVegPerf::ResolveAuto(CVarExoVegWPOCullCm.GetValueOnGameThread(), GWPOCullAutoCm)), 0, 200000);
	const int32 WPOVelocity = CVarExoVegWPOVelocity.GetValueOnGameThread() != 0 ? 1 : 0;
	const float CullScale = FMath::Clamp(CVarExoVegCullScale.GetValueOnGameThread(), 0.25f, 2.0f);

	const bool bHadValues = bPerfSettingsValid;
	const bool bDiffers = !bHadValues
		|| ShrubShadows != AppliedShrubShadows
		|| WPOCullCm != AppliedWPOCullCm
		|| WPOVelocity != AppliedWPOVelocity
		|| !FMath::IsNearlyEqual(CullScale, AppliedCullScale, 0.001f);
	if (!bForce && !bDiffers)
	{
		return;
	}

	AppliedShrubShadows = ShrubShadows;
	AppliedWPOCullCm = WPOCullCm;
	AppliedWPOVelocity = WPOVelocity;
	AppliedCullScale = CullScale;
	bPerfSettingsValid = true;

	for (FVisualComponent& Record : VisualComponents)
	{
		ApplyPerfToComponent(Record);
	}

	if (bHadValues && bDiffers)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoVegPerf: shrubShadows=%d wpoDisableCm=%d wpoWritesVelocity=%d cullScale=%.2f (auto resolved from %s preset) | %d HISM component(s) updated."),
			AppliedShrubShadows, AppliedWPOCullCm, AppliedWPOVelocity, AppliedCullScale, ExoVegPerf::PresetName(ExoVegPerf::GetQualityPresetIndex()), VisualComponents.Num());
	}
}

void AExoVegetationWorldActor::ApplyPerfToComponent(FVisualComponent& Record) const
{
	UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
	if (Comp == nullptr)
	{
		return;
	}

	const bool bGrass = Record.Kind == EVegetationKind::Grass;
	// Shadows: grass never, shrubs only when Exo.Veg.ShrubShadows resolves to 1.
	const bool bWantShadow = !bGrass && AppliedShrubShadows != 0;
	if (Comp->CastShadow != bWantShadow)
	{
		Comp->SetCastShadow(bWantShadow); // marks the render state dirty when it changed
	}
	if (Comp->bCastDynamicShadow != bWantShadow)
	{
		Comp->bCastDynamicShadow = bWantShadow;
		Comp->MarkRenderStateDirty();
	}

	// WPO velocity output: read once when the primitive scene proxy is built -> proxy rebuild on change.
	const bool bWantWPOVelocity = AppliedWPOVelocity != 0;
	if (Comp->bWorldPositionOffsetWritesVelocity != bWantWPOVelocity)
	{
		Comp->bWorldPositionOffsetWritesVelocity = bWantWPOVelocity;
		Comp->MarkRenderStateDirty();
	}

	// Shadow page / Lumen / ray-tracing flags stay off for grass and shrubs regardless of ShrubShadows (kept as a
	// defensive invariant in case a component was created with different flags).
	if (Comp->bAffectDistanceFieldLighting || Comp->bVisibleInRayTracing || Comp->bAffectDynamicIndirectLighting)
	{
		Comp->bAffectDistanceFieldLighting = false;
		Comp->bVisibleInRayTracing = false;
		Comp->bAffectDynamicIndirectLighting = false;
		Comp->MarkRenderStateDirty();
	}

	ApplyCullDistances(Record);
}

void AExoVegetationWorldActor::ApplyCullDistances(FVisualComponent& Record) const
{
	UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
	if (Comp == nullptr)
	{
		return;
	}

	float DetailedEnd = Lods.GrassDetailedCm;
	float FarEnd = Lods.GrassFarCm;
	switch (Record.Kind)
	{
	case EVegetationKind::Shrub:
		DetailedEnd = Lods.ShrubDetailedCm;
		FarEnd = Lods.ShrubFarCm;
		break;
	case EVegetationKind::Grass:
	default:
		break;
	}

	// Stage 5.7 OPT-VEG: Exo.Veg.CullScale multiplies all grass/shrub cull distances (1.0 = legacy distances).
	const float CullScale = FMath::Clamp(AppliedCullScale, 0.02f, 4.0f);
	int32 EndCull = 1;
	if (Record.bLow != 0)
	{
		// Low LOD (cheap static far-ring MI) takes over before the detailed LOD hard-culls: it starts
		// fading in at 88% of the detailed end distance and lives up to the category far distance.
		EndCull = FMath::Max(1, FMath::RoundToInt32(FarEnd * CullScale));
		int32 StartCull = FMath::RoundToInt32(DetailedEnd * 0.88f * CullScale);
		StartCull = FMath::Clamp(StartCull, 0, EndCull - 1);
		Comp->SetCullDistances(StartCull, EndCull);
	}
	else
	{
		// Detailed LOD is visible from the camera and disappears at the detailed end distance.
		EndCull = FMath::Max(1, FMath::RoundToInt32(DetailedEnd * CullScale));
		Comp->SetCullDistances(0, EndCull);
	}

	// Stage 5.7 OPT-VEG: disable wind WPO beyond AppliedWPOCullCm so distant instances skip the WPO material graph
	// in the base pass and VSM shadow pages can be cached for them (VirtualShadowMapIsWPOAllowed).
	const int32 WPODisableCm = ResolveWPODisableDistanceCm(EndCull);
	if (Comp->GetWorldPositionOffsetDisableDistance() != WPODisableCm)
	{
		Comp->SetWorldPositionOffsetDisableDistance(WPODisableCm);
		// Non-Nanite / ISM scene proxies only read WorldPositionOffsetDisableDistance at construction (their runtime
		// setter is the empty base implementation), so rebuild the proxy once to bake the new value.
		Comp->MarkRenderStateDirty();
	}
}

int32 AExoVegetationWorldActor::ResolveWPODisableDistanceCm(int32 ComponentEndCull) const
{
	if (AppliedWPOCullCm <= 0)
	{
		return 0; // WPO never disabled (legacy)
	}
	// Clamped to 92% of the component's own end cull distance so the disable point always lies inside the visible
	// ring (WPO at 0..92% of the ring, static geometry for the last 8%: subtle, the ring edge is already tiny).
	const int32 MaxDisableCm = FMath::Max(50, FMath::RoundToInt32(static_cast<float>(FMath::Max(1, ComponentEndCull)) * 0.92f));
	return FMath::Clamp(AppliedWPOCullCm, 50, MaxDisableCm);
}

FExoVegetationVisualStats AExoVegetationWorldActor::GetVisualStats() const
{
	FExoVegetationVisualStats Out;
	Out.PhysicalBodies = 0; // HISM components are NoCollision + bDisableCollision: never any physics bodies

	for (const FVisualComponent& Record : VisualComponents)
	{
		// Cheap invariant check (one-shot log): the mirror must always have exactly one slot per HISM
		// instance. A mismatch would mean the engine changed RemoveInstance/AddInstance index behaviour.
		const int32 EngineCount = Record.Component != nullptr ? Record.Component->GetInstanceCount() : 0;
		if (EngineCount != Record.IndexToHandle.Num() && !bWarnedMirrorDesync)
		{
			bWarnedMirrorDesync = true;
			UE_LOG(LogExoWorld, Error, TEXT("AExoVegetationWorldActor: handle mirror desync (HISM has %d instances, table has %d)."), EngineCount, Record.IndexToHandle.Num());
		}

		int32 LiveInstances = 0;
		for (const uint64 Handle : Record.IndexToHandle)
		{
			LiveInstances += (Handle != 0) ? 1 : 0;
		}
		if (LiveInstances <= 0)
		{
			continue;
		}

		++Out.ActiveComponents;
		Out.TotalInstances += LiveInstances;

		const bool bLow = Record.bLow != 0;
		switch (Record.Kind)
		{
		case EVegetationKind::Tree:
			if (bLow) { Out.TreeLowInstances += LiveInstances; } else { Out.TreeDetailedInstances += LiveInstances; }
			break;
		case EVegetationKind::Shrub:
			if (bLow) { Out.ShrubLowInstances += LiveInstances; } else { Out.ShrubDetailedInstances += LiveInstances; }
			break;
		case EVegetationKind::Grass:
			if (bLow) { Out.GrassLowInstances += LiveInstances; } else { Out.GrassDetailedInstances += LiveInstances; }
			break;
		default:
			break;
		}
	}

	Stats = Out;
	return Out;
}

// ============================================================================ Stage 5.5 spawn-in growth

float AExoVegetationWorldActor::ComputeSpawnStartScale(EVegetationKind Kind, float DistanceCm) const
{
	if (!bSpawnAnimEnabled)
	{
		return 1.0f;
	}
	// HISM instance cull distances are scaled by r.ViewDistanceScale on the render thread (1.0 in this project, 0.6
	// for some presets): assume at least 1.0 so the start-scale band covers the widest possible visible range.
	const float ViewScale = FMath::Clamp(FMath::Max(1.0f, GetCachedScalabilityCVars().ViewDistanceScale), 1.0f, 4.0f);
	// Stage 5.7 OPT-VEG: the visible range also includes Exo.Veg.CullScale (clamped like ApplyCullDistances).
	const float CullScale = FMath::Clamp(AppliedCullScale, 0.25f, 2.0f);
	const float Far = (Kind == EVegetationKind::Shrub ? Lods.ShrubFarCm : Lods.GrassFarCm) * ViewScale * CullScale;
	if (DistanceCm > Far + GrowthLeadCm)
	{
		// Far beyond the cull distance: invisible now and for the next several seconds at any walk speed.
		// Add at full size (already "mature") so no per-frame growth work is ever spent on it.
		return 1.0f;
	}
	const float NearEnd = Far * 0.9f;
	if (DistanceCm <= NearEnd)
	{
		// Inside (or at the edge of) the visible range: start tiny, embedded at the base.
		return GrowthNearStartScale;
	}
	// Leading band beyond the visible range: start larger so the instance is already mostly grown when it
	// enters the cull radius (grown while still invisible).
	const float Alpha = FMath::Clamp((DistanceCm - NearEnd) / FMath::Max(1.0f, Far + GrowthLeadCm - NearEnd), 0.0f, 1.0f);
	return FMath::Lerp(GrowthNearStartScale, GrowthFarStartScale, Alpha);
}

void AExoVegetationWorldActor::AdvanceSpawnAnimation(float DeltaSeconds)
{
	const double StartSeconds = FPlatformTime::Seconds();
	// Stage 5.7 OPT-VEG: live cvar poll (four cvar reads + compare; no-op unless Exo.Veg.ShrubShadows /
	// Exo.Veg.WPO.CullCm / Exo.Veg.WPO.Velocity / Exo.Veg.CullScale or the quality preset changed).
	ApplyPerfSettings(false);
	GrowthClock += FMath::Max(0.0f, DeltaSeconds);

	// Budget: growth updates are scale-only in-place HISM updates; keep the per-frame cost bounded even when a
	// teleport/spawn loads dozens of chunks at once. Entries deferred by the budget are evaluated against the shared
	// clock next frame, so they never lose progress.
	int32 Budget = 8000;
	constexpr double MaxFrameSeconds = 0.0012; // 1.2 ms

	for (FVisualComponent& Record : VisualComponents)
	{
		if (Record.Growing.Num() == 0)
		{
			continue;
		}
		UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
		if (Comp == nullptr)
		{
			Record.Growing.Reset();
			continue;
		}
		if (Record.bGrowthDirty && Record.Growing.Num() > 1)
		{
			Record.Growing.Sort([](const FVisualComponent::FGrowthInstance& A, const FVisualComponent::FGrowthInstance& B)
			{
				return A.InstanceIndex < B.InstanceIndex;
			});
			Record.bGrowthDirty = false;
		}

		const int32 InstanceCount = Comp->GetInstanceCount();
		const int32 NumEntries = Record.Growing.Num();
		int32 Read = 0;
		int32 Write = 0;
		bool bStopAll = false;
		while (Read < NumEntries)
		{
			if (Record.Growing[Read].InstanceIndex < 0 || Record.Growing[Read].InstanceIndex >= InstanceCount)
			{
				++Read; // stale entry (instance vanished): drop it
				continue;
			}
			// Contiguous run of growing instances -> one HISM batch update.
			int32 RunEnd = Read + 1;
			while (RunEnd < NumEntries
				&& Record.Growing[RunEnd].InstanceIndex == Record.Growing[RunEnd - 1].InstanceIndex + 1
				&& Record.Growing[RunEnd].InstanceIndex < InstanceCount)
			{
				++RunEnd;
			}
			const int32 RunLen = RunEnd - Read;
			const bool bOverBudget = Budget < RunLen || FPlatformTime::Seconds() - StartSeconds > MaxFrameSeconds;
			if (bOverBudget)
			{
				// Defer this run and everything after it to the next frame.
				for (int32 k = Read; k < NumEntries; ++k)
				{
					if (Record.Growing[k].InstanceIndex >= 0 && Record.Growing[k].InstanceIndex < InstanceCount)
					{
						if (Write != k)
						{
							Record.Growing[Write] = Record.Growing[k];
						}
						++Write;
					}
				}
				Read = NumEntries;
				bStopAll = true;
				break;
			}

			GrowthScratch.Reset();
			GrowthScratch.Reserve(RunLen);
			const int32 RunStart = Record.Growing[Read].InstanceIndex;
			bool bAnyUpdate = false;
			for (int32 k = Read; k < RunEnd; ++k)
			{
				FVisualComponent::FGrowthInstance& E = Record.Growing[k];
				const float Age = GrowthClock - E.StartClock - E.Delay;
				float Factor;
				bool bDone = false;
				if (Age <= 0.0f)
				{
					Factor = E.StartScale; // per-plant delay: still at its start size
				}
				else if (Age >= E.Duration)
				{
					Factor = 1.0f;
					bDone = true;
				}
				else
				{
					// Ease-out cubic: springs up quickly, then settles gently into full size.
					const float T = Age / E.Duration;
					const float Inv = 1.0f - T;
					const float Ease = 1.0f - Inv * Inv * Inv;
					Factor = FMath::Lerp(E.StartScale, 1.0f, Ease);
				}
				FTransform T = E.FullTransform;
				T.SetScale3D(E.FullTransform.GetScale3D() * static_cast<double>(Factor));
				GrowthScratch.Add(T);
				E.bFinished = bDone;
				bAnyUpdate = true;
			}
			if (bAnyUpdate)
			{
				// bWorldSpace = true (actor root is at the world origin), bMarkRenderStateDirty = false: HISM
				// updates scale in place and the instance data manager forwards only the changed transforms.
				Comp->BatchUpdateInstancesTransforms(RunStart, GrowthScratch, /*bWorldSpace*/ true, /*bMarkRenderStateDirty*/ false, /*bTeleport*/ true);
				Budget -= RunLen;
			}
			for (int32 k = Read; k < RunEnd; ++k)
			{
				if (!Record.Growing[k].bFinished)
				{
					if (Write != k)
					{
						Record.Growing[Write] = Record.Growing[k];
					}
					++Write;
				}
				else
				{
					++SpawnCompletedTotal;
				}
			}
			Read = RunEnd;
			if (bStopAll)
			{
				break;
			}
		}
		Record.Growing.SetNum(Write, EAllowShrinking::No);
	}

	LastAnimMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
	if (ExoStreamLogEnabled() && GrowLogAdded > 0 && (StartSeconds - GrowLogLastReal) >= 0.25)
	{
		GrowLogLastReal = StartSeconds;
		UE_LOG(LogExoWorld, Log, TEXT("ExoVegGrow: added=%d instances (growing=%d startScale %.2f..%.2f [<=%.2f = near, visible-range start], far/full-size=%d) growingNow=%d anim=%.2fms"),
			GrowLogAdded, GrowLogGrow, GrowLogGrow > 0 ? GrowLogMinStart : 1.0f, GrowLogGrow > 0 ? GrowLogMaxStart : 1.0f, GrowthFarStartScale, GrowLogFull, GetGrowingInstanceCount(), LastAnimMs);
		GrowLogAdded = 0;
		GrowLogGrow = 0;
		GrowLogFull = 0;
		GrowLogMinStart = 1.0f;
		GrowLogMaxStart = 0.0f;
	}
}

void AExoVegetationWorldActor::FinishAllSpawnAnimation()
{
	for (FVisualComponent& Record : VisualComponents)
	{
		UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
		if (Comp != nullptr)
		{
			for (const FVisualComponent::FGrowthInstance& E : Record.Growing)
			{
				Comp->UpdateInstanceTransform(E.InstanceIndex, E.FullTransform, /*bWorldSpace*/ true, /*bMarkRenderStateDirty*/ false, /*bTeleport*/ true);
			}
		}
		SpawnCompletedTotal += Record.Growing.Num();
		Record.Growing.Reset();
		Record.bGrowthDirty = false;
	}
}

int32 AExoVegetationWorldActor::GetGrowingInstanceCount() const
{
	int32 Count = 0;
	for (const FVisualComponent& Record : VisualComponents)
	{
		Count += Record.Growing.Num();
	}
	return Count;
}

void AExoVegetationWorldActor::PatchGrowthOnRemove(FVisualComponent& Record, int32 RemovedIndex, int32 LastIndex)
{
	if (Record.Growing.Num() == 0)
	{
		return;
	}
	for (int32 i = Record.Growing.Num() - 1; i >= 0; --i)
	{
		const int32 Idx = Record.Growing[i].InstanceIndex;
		if (Idx == RemovedIndex)
		{
			Record.Growing.RemoveAtSwap(i, 1, EAllowShrinking::No);
		}
		else if (LastIndex >= 0 && Idx == LastIndex)
		{
			Record.Growing[i].InstanceIndex = RemovedIndex;
			Record.bGrowthDirty = true;
		}
	}
}

void AExoVegetationWorldActor::DestroyAllComponents()
{
	for (FVisualComponent& Record : VisualComponents)
	{
		if (UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get())
		{
			// Unregisters from the scene, destroys the render proxy and removes the component from the
			// actor's owned/instance component lists.
			Comp->DestroyComponent();
		}
		Record.Component = nullptr;
		Record.WindMIDs.Reset();
		Record.IndexToHandle.Reset();
		Record.Growing.Reset();
		Record.bGrowthDirty = false;
	}
	VisualComponents.Reset();
	ComponentLookup.Reset();
	Handles.Reset();
	ActiveMIDs.Reset();
}
