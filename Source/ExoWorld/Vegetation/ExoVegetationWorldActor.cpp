#include "Vegetation/ExoVegetationWorldActor.h"

#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Core/ExoLog.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Vegetation/ExoVegetationRenderLibrary.h"
#include "Vegetation/ExoVegetationSpecies.h"

/**
 * Implementation notes (see GRASS_AND_SHRUBS.md):
 *  - One HISM component per (species, resolved manifest entry, detailed/low). Components are created
 *    on the first Add* for that key and live until InitializeVisuals()/actor destruction.
 *  - Handles are opaque monotonic uint64 values. For every component, IndexToHandle[i] is the handle of
 *    HISM instance i, and Handles[handle] caches (component, index). Add = append; Remove = HISM
 *    swap-remove mirrored on the tables. All per-instance operations are O(1) average.
 *  - The manifest "ground_offset_cm" is added to the base transform's world Z (mesh pivot correction so
 *    the model sits on the terrain point supplied by the subsystem). Rotation and scale are untouched.
 *  - UE 5.9 has no per-component "dithered LOD transition" toggle on instanced mesh components (the old
 *    primitive flag is gone; dithering is driven by the material's Dithered LOD Transition setting and
 *    the per-instance fade). The actor only configures cull distances.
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
	USceneComponent* SceneRoot = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SceneRoot->SetMobility(EComponentMobility::Movable);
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
	bVisualsInitialized = true;
	NumSpeciesWithDetailedMesh = 0;

	// Game-thread load of Content/Vegetation/render_manifest.json (naming-convention fallback if missing).
	FExoVegetationRenderLibrary::EnsureLoaded();

	const int32 NumSpecies = FExoVegetationSpeciesRegistry::Num();
	int32 SpeciesWithDetailedMesh = 0;

	for (int32 Index = 0; Index < NumSpecies; ++Index)
	{
		const EVegetationSpecies Species = static_cast<EVegetationSpecies>(Index);
		const int32 VariantCount = FMath::Clamp(FExoVegetationSpeciesRegistry::VariantCount(Species), 1, 255);

		// A species is renderable when at least one detailed variant resolves to a loadable mesh.
		// LoadMeshCached also fills the negative cache so Add* does not retry missing assets.
		for (int32 Variant = 0; Variant < VariantCount; ++Variant)
		{
			const FExoVegetationRenderLibrary::FMeshEntry Entry = FExoVegetationRenderLibrary::GetMeshEntry(Species, static_cast<uint8>(Variant), /*bLow*/ false);
			if (!Entry.MeshPath.IsEmpty() && LoadMeshCached(Entry.MeshPath) != nullptr)
			{
				++SpeciesWithDetailedMesh;
				break;
			}
		}
	}

	NumSpeciesWithDetailedMesh = SpeciesWithDetailedMesh;

	UE_LOG(LogExoWorld, Log, TEXT("AExoVegetationWorldActor: visuals initialized at %s | manifest=%s | %d/%d species with a loadable detailed mesh | lod cm: trees %.0f/%.0f, shrubs %.0f/%.0f, grass %.0f/%.0f."),
		*GetName(),
		FExoVegetationRenderLibrary::HasManifest() ? TEXT("yes") : TEXT("no (naming-convention fallback)"),
		SpeciesWithDetailedMesh, NumSpecies,
		Lods.TreeDetailedCm, Lods.TreeFarCm,
		Lods.ShrubDetailedCm, Lods.ShrubFarCm,
		Lods.GrassDetailedCm, Lods.GrassFarCm);

	return SpeciesWithDetailedMesh;
}

void AExoVegetationWorldActor::AddTreeVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles)
{
	AddVisualPair(EVegetationKind::Tree, PlantId, Species, Variant, BaseTransform, OutVisualHandles);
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
	// Defensive lazy init: InitializeVisuals is normally called right after spawning the actor.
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

	// Manifest semantics: BaseTransform is the terrain contact point (location/yaw/scale from the
	// subsystem); ground_offset_cm shifts the mesh along world Z only so its pivot matches the ground.
	const FVector InstanceLocation = BaseTransform.GetLocation() + FVector(0.0, 0.0, static_cast<double>(GroundOffsetCm));
	const FTransform InstanceTransform(BaseTransform.GetRotation(), InstanceLocation, BaseTransform.GetScale3D() * static_cast<double>(EntryScale));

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

int32 AExoVegetationWorldActor::ResolveEntryIndex(EVegetationSpecies Species, uint8 Variant, bool bLow) const
{
	const uint32 ResolveKey = MakeResolveKey(Species, Variant, bLow);
	if (const int32* Cached = ResolvedEntryCache.Find(ResolveKey))
	{
		return *Cached;
	}

	int32 Resolved = INDEX_NONE;
	const FExoVegetationRenderLibrary::FMeshEntry Requested = FExoVegetationRenderLibrary::GetMeshEntry(Species, Variant, bLow);
	if (!Requested.MeshPath.IsEmpty())
	{
		// GetMeshEntry clamps the variant to the manifest array size and falls back to detailed when a
		// species has no low entries. Find the canonical (lowest) variant index that returns the same
		// mesh + offset so requests that resolve to one asset share one HISM component.
		Resolved = static_cast<int32>(Variant);
		for (int32 Candidate = 0; Candidate < static_cast<int32>(Variant); ++Candidate)
		{
			const FExoVegetationRenderLibrary::FMeshEntry Entry = FExoVegetationRenderLibrary::GetMeshEntry(Species, static_cast<uint8>(Candidate), bLow);
			if (Entry.MeshPath == Requested.MeshPath && Entry.GroundOffsetCm == Requested.GroundOffsetCm && Entry.Scale == Requested.Scale)
			{
				Resolved = Candidate;
				break;
			}
		}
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

int32 AExoVegetationWorldActor::EnsureComponent(EVegetationSpecies Species, uint8 Variant, bool bLow, float& OutGroundOffsetCm, float& OutScale)
{
	OutGroundOffsetCm = 0.0f;
	OutScale = 1.0f;

	const int32 EntryIndex = ResolveEntryIndex(Species, Variant, bLow);
	if (EntryIndex == INDEX_NONE)
	{
		return INDEX_NONE; // species has no manifest entry and no naming-convention mesh for this lod
	}

	const FExoVegetationRenderLibrary::FMeshEntry Entry = FExoVegetationRenderLibrary::GetMeshEntry(Species, static_cast<uint8>(EntryIndex), bLow);
	if (Entry.MeshPath.IsEmpty())
	{
		return INDEX_NONE;
	}
	OutGroundOffsetCm = Entry.GroundOffsetCm;
	OutScale = Entry.Scale;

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

	UStaticMesh* Mesh = LoadMeshCached(Entry.MeshPath);
	if (Mesh == nullptr)
	{
		return INDEX_NONE; // asset missing: add nothing, never crash
	}

	const EVegetationKind Kind = FExoVegetationSpeciesRegistry::GetKind(Species);
	const bool bGrass = Kind == EVegetationKind::Grass;

	UHierarchicalInstancedStaticMeshComponent* Comp = NewObject<UHierarchicalInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
	if (Comp == nullptr)
	{
		return INDEX_NONE;
	}

	// Movable: the component is created at runtime and receives instances while playing.
	Comp->SetMobility(EComponentMobility::Movable);
	if (RootComponent != nullptr)
	{
		Comp->SetupAttachment(RootComponent);
	}
	// Static mesh contains the wind materials (our materials read MPC_ExoWind; Frostscape-native meshes read
	// MPC_GlobalWind via Pivot Painter 2.0). No material overrides here; Frostscape-native components get WPO
	// disabled after registration (see the end of EnsureComponent).
	Comp->SetStaticMesh(Mesh);

	// Visual-only: no collision, no overlaps, no navigation, no decals, no occluder.
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->bDisableCollision = true; // ISM never creates a physics state / body when this is set
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetReceivesDecals(false);
	Comp->bUseAsOccluder = false;

	// Grass is cheap ground cover: no shadows, no distance-field contribution, no ray-tracing geometry.
	// Trees and shrubs cast shadows and feed Lumen distance-field indirect lighting.
	Comp->SetCastShadow(!bGrass);
	Comp->bCastDynamicShadow = !bGrass;
	Comp->bAffectDistanceFieldLighting = !bGrass;
	Comp->bVisibleInRayTracing = !bGrass;

	// Instance thinning is decided by the subsystem (density filter); the engine must not drop instances
	// behind our back or the handle mirror would not match PerInstanceSMData.
	Comp->bEnableDensityScaling = false;

	// Ownership + GC: owned by this actor (removed on DestroyComponent / actor destruction).
	AddInstanceComponent(Comp);
	AddOwnedComponent(Comp);

	Comp->RegisterComponent();
	if (!Comp->IsRegistered())
	{
		UE_LOG(LogExoWorld, Warning, TEXT("AExoVegetationWorldActor: failed to register HISM component for species '%s' (mesh '%s')."),
			*FExoVegetationRenderLibrary::GetSpeciesKey(Species), *Entry.MeshPath);
		Comp->DestroyComponent();
		return INDEX_NONE;
	}

	FVisualComponent Record;
	Record.Component = Comp;
	Record.Kind = Kind;
	Record.bLow = bLow ? 1 : 0;

	const int32 NewIndex = VisualComponents.Add(MoveTemp(Record));
	ComponentLookup.Add(LookupKey, NewIndex);
	// New components immediately get the current LOD/cull configuration.
	ApplyCullDistances(VisualComponents[NewIndex]);

	// Stage 2.5 wind fix: Frostscape-native meshes (hemlocks, ferns, bushes) use the read-only pack's Pivot Painter
	// 2.0 wind materials, which rotate the whole hierarchy (trunk + crown) from MPC_GlobalWind. Even strongly
	// reduced collection values still produced fast, trunk-wide twitching on 20 m hemlocks, so WPO evaluation is
	// switched off on these components: they render static. Wind stays on OUR materials (broadleaf Nanite trees,
	// procedural grass): slow waves + near-only camera fade, all driven by MPC_ExoWind.
	if (Entry.MeshPath.StartsWith(TEXT("/Game/Frostscape/")))
	{
		Comp->SetEvaluateWorldPositionOffset(false);
		Comp->SetEvaluateWorldPositionOffsetInRayTracing(false);
		Comp->MarkRenderStateDirty();
		if (!bLoggedFrostscapeWindDisabled)
		{
			bLoggedFrostscapeWindDisabled = true;
			UE_LOG(LogExoWorld, Log, TEXT("AExoVegetationWorldActor: WPO disabled on Frostscape-native components (first: '%s'); pack Pivot Painter 2.0 wind twitched too fast (trunk included) - these meshes render static, wind runs on our vegetation materials."), *Entry.MeshPath);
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
		return;
	}

	Handles.Remove(VisualHandle);

	const int32 LastIndex = CountBefore - 1;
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

	for (FVisualComponent& Record : VisualComponents)
	{
		ApplyCullDistances(Record);
	}
}

void AExoVegetationWorldActor::ApplyCullDistances(FVisualComponent& Record) const
{
	UHierarchicalInstancedStaticMeshComponent* Comp = Record.Component.Get();
	if (Comp == nullptr)
	{
		return;
	}

	float DetailedEnd = Lods.TreeDetailedCm;
	float FarEnd = Lods.TreeFarCm;
	switch (Record.Kind)
	{
	case EVegetationKind::Shrub:
		DetailedEnd = Lods.ShrubDetailedCm;
		FarEnd = Lods.ShrubFarCm;
		break;
	case EVegetationKind::Grass:
		DetailedEnd = Lods.GrassDetailedCm;
		FarEnd = Lods.GrassFarCm;
		break;
	case EVegetationKind::Tree:
	default:
		break;
	}

	if (Record.bLow != 0)
	{
		// Low LOD takes over before the detailed LOD hard-culls: it starts fading in at 88% of the
		// detailed end distance and lives up to the category far distance.
		const int32 EndCull = FMath::Max(1, FMath::RoundToInt32(FarEnd));
		int32 StartCull = FMath::RoundToInt32(DetailedEnd * 0.88f);
		StartCull = FMath::Clamp(StartCull, 0, EndCull - 1);
		Comp->SetCullDistances(StartCull, EndCull);
	}
	else
	{
		// Detailed LOD is visible from the camera and disappears at the detailed end distance.
		const int32 EndCull = FMath::Max(1, FMath::RoundToInt32(DetailedEnd));
		Comp->SetCullDistances(0, EndCull);
	}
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
		Record.IndexToHandle.Reset();
	}
	VisualComponents.Reset();
	ComponentLookup.Reset();
	Handles.Reset();
}
