#include "Tests/ExoSelfTestCommandlet.h"
#include "Character/ExoPlayerCharacter.h"
#include "Core/ExoLog.h"
#include "Core/ExoTypes.h"
#include "Geology/ExoGeologyModel.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Mining/ExoMiningTools.h"
#include "Mining/ExoStabilitySolver.h"
#include "Networking/ExoDeltaBatcher.h"
#include "Networking/ExoVegBatcher.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoBuildingRegistry.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoProfileComponent.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoBlockMerge.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoStructureOps.h"
#include "Construction/ExoPowerNetwork.h"
#include "Construction/ExoStructureLights.h"
#include "Character/ExoFlashlight.h"
#include "Construction/ExoIndustry.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoItemNetwork.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoBaseSummary.h"
#include "Rendering/ExoInteriorProbe.h"
#include "Rendering/ExoCineLook.h"
#include "Character/ExoSeatControl.h"
#include "Audio/ExoGameAudioSubsystem.h"
#include "Water/ExoWaterAudio.h"
#include "Character/ExoCharacterMovement.h"
#include "Stage4/ExoPickupsSelfTest.h"
#include "Rendering/ExoSkyQA.h"
#include "Construction/ExoVehiclePhysics.h"
#include "World/ExoFarTerrainSubsystem.h"
#include "UI/ExoLocalization.h"
#include "UI/ExoSeatedHudModel.h"
#include "UI/ExoUISubsystem.h"
#include "Vegetation/ExoVegetationGenerator.h"
#include "Vegetation/ExoVegetationRenderLibrary.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Trees/ExoTreeGenerator.h"
#include "Trees/ExoTreePersistence.h"
#include "Trees/ExoTreeRegistry.h"
#include "Trees/ExoTreeTypes.h"
#include "Persistence/ExoWorldPersistence.h"
#include "Rocks/ExoLooseRockSubsystem.h"
#include "Voxel/ExoChunkMesher.h"
#include "Voxel/ExoVoxelData.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoHydrologyInternal.h"
#include "Water/ExoRiverSources.h"
#include "Water/ExoWaterMist.h"
#include "Water/ExoWaterSimulation.h"
#include "WorldGen/ExoWorldGenerator.h"
#include "WorldGen/ExoTurfField.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"

namespace
{
	int32 GFailures = 0;
	int32 GChecks = 0;

	void Check(bool bCondition, const FString& Label)
	{
		++GChecks;
		if (bCondition)
		{
			UE_LOG(LogExoWorld, Display, TEXT("[PASS] %s"), *Label);
		}
		else
		{
			++GFailures;
			UE_LOG(LogExoWorld, Error, TEXT("[FAIL] %s"), *Label);
		}
	}

	/** Analytic test world: half-space (ground below z = 0) with one spherical cavity. */
	class FSelfTestWorldQuery final : public IExoVoxelWorldQuery
	{
	public:
		virtual bool IsSolidAtCm(const FVector& P) const override
		{
			// Fully enclosed spherical cavity: every cell outside r=420 is solid, so the local
			// solver lattice always sees a roof above the cavity.
			return FVector::Dist(P, FVector(0.0, 0.0, 0.0)) > 420.0;
		}
		virtual EExoMaterial GetMaterialAtCm(const FVector& P) const override
		{
			return IsSolidAtCm(P) ? EExoMaterial::Stone : EExoMaterial::Air;
		}
	};
}

UExoSelfTestCommandlet::UExoSelfTestCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = true;
}

int32 UExoSelfTestCommandlet::Main(const FString& Params)
{
	using namespace ExoWorldConst;
	GFailures = 0;
	GChecks = 0;

	UE_LOG(LogExoWorld, Display, TEXT("=== ExoWorld Stage 1 self-test ==="));
	FExoMaterialRegistry::LoadDataAssetOverrides();

	// ---------------------------------------------------------------- Materials
	for (int32 i = 1; i < static_cast<int32>(EExoMaterial::Count); ++i)
	{
		const EExoMaterial Id = static_cast<EExoMaterial>(i);
		const FExoMaterialDef& Def = FExoMaterialRegistry::Get(Id);
		Check(Def.Id == Id && !Def.Key.IsEmpty() && Def.Physical.DensityKgM3 > 100.0f && Def.Mining.MiningTimeSeconds > 0.0f,
			FString::Printf(TEXT("Material definition valid: %s (density %.0f, mining %.2fs)"), *Def.Key, Def.Physical.DensityKgM3, Def.Mining.MiningTimeSeconds));
	}
	Check(FExoMaterialRegistry::Get(EExoMaterial::Philonite).Ore.Form != EExoOreForm::None, TEXT("Philonite has an ore geology form"));
	Check(FExoMaterialRegistry::IsOre(EExoMaterial::Gold) && !FExoMaterialRegistry::IsOre(EExoMaterial::Soil), TEXT("Ore classification"));

	// ---------------------------------------------------------------- Determinism + meshing
	FExoWorldGenerator Generator;
	Generator.Initialize(20261227u, 32, 100.0f);
	Check(Generator.GetSeed() == 20261227u && Generator.GetChunkCells() == 32, TEXT("Generator initialised with seed/parameters"));

	FExoChunkData DataA;
	FExoChunkData DataB;
	const FIntVector Coord(0, 0, 0);
	double T0 = FPlatformTime::Seconds();
	Generator.GenerateChunk(Coord, DataA);
	const double GenMs = (FPlatformTime::Seconds() - T0) * 1000.0;
	Generator.GenerateChunk(Coord, DataB);
	bool bIdentical = DataA.IsAllocated() && DataB.IsAllocated() && DataA.Sdf == DataB.Sdf && DataA.Material == DataB.Material;
	Check(bIdentical, FString::Printf(TEXT("Chunk base generation deterministic (%.1f ms, %d cells)"), GenMs, DataA.Sdf.Num()));
	Check(DataA.Sdf.Num() > 0 && DataA.CountSolidSamples() > 0, FString::Printf(TEXT("Chunk contains solid samples (%d / %d)"), DataA.CountSolidSamples(), DataA.Sdf.Num()));

	// Shared boundary planes between neighbours must agree bit for bit.
	FExoChunkData East, North, Down;
	Generator.GenerateChunk(Coord + FIntVector(1, 0, 0), East);
	Generator.GenerateChunk(Coord + FIntVector(0, 1, 0), North);
	Generator.GenerateChunk(Coord + FIntVector(0, 0, -1), Down);
	bool bSeamEast = true;
	bool bSeamNorth = true;
	bool bSeamDown = true;
	// Shared lattice: sample index i maps to local (i-1)*Voxel. The three overlapping sample
	// planes between neighbours are A[Cells+k] == Neighbour[k] for k=0,1,2.
	const int32 N = DataA.Cells;
	for (int32 k = 0; k < 3; ++k)
	{
		for (int32 y = 0; y < DataA.Dim(); ++y)
		{
			for (int32 z = 0; z < DataA.Dim(); ++z)
			{
				if (DataA.GetSdf(N + k, y, z) != East.GetSdf(k, y, z))
				{
					bSeamEast = false;
				}
			}
		}
		for (int32 x = 0; x < DataA.Dim(); ++x)
		{
			for (int32 z = 0; z < DataA.Dim(); ++z)
			{
				if (DataA.GetSdf(x, N + k, z) != North.GetSdf(x, k, z))
				{
					bSeamNorth = false;
				}
			}
		}
		for (int32 x = 0; x < DataA.Dim(); ++x)
		{
			for (int32 y = 0; y < DataA.Dim(); ++y)
			{
				if (DataA.GetSdf(x, y, k) != Down.GetSdf(x, y, N + k))
				{
					bSeamDown = false;
				}
			}
		}
	}
	if (!(bSeamEast && bSeamNorth && bSeamDown))
	{
		UE_LOG(LogExoWorld, Error, TEXT("Seam diagnostics: east=%d north=%d down=%d"), bSeamEast ? 1 : 0, bSeamNorth ? 1 : 0, bSeamDown ? 1 : 0);
	}
	Check(bSeamEast && bSeamNorth && bSeamDown, TEXT("Chunk boundary samples identical across all three axes"));

	FExoMeshBuffers MeshLOD0;
	FExoMeshBuildStats Stats;
	T0 = FPlatformTime::Seconds();
	FExoChunkMesher::Build(DataA, 0, false, MeshLOD0, &Stats);
	const double MeshMs = (FPlatformTime::Seconds() - T0) * 1000.0;
	Check(MeshLOD0.NumTriangles > 100 && MeshLOD0.NumVertices > 50, FString::Printf(TEXT("Surface Nets LOD0 extracted (%d tris, %d verts, %.1f ms)"), MeshLOD0.NumTriangles, MeshLOD0.NumVertices, MeshMs));

	FExoMeshBuffers MeshLOD1;
	FExoChunkMesher::Build(DataA, 1, true, MeshLOD1, &Stats);
	Check(MeshLOD1.NumTriangles > 0 && MeshLOD1.NumTriangles < MeshLOD0.NumTriangles * 2, FString::Printf(TEXT("LOD1 mesh is lighter and has skirts (%d tris)"), MeshLOD1.NumTriangles));

	// Winding check: averaged geometric normal for a mostly downward-facing terrain surface should point to air (+Z).
	double AvgNormalZ = 0.0;
	int64 TriChecked = 0;
	for (const FExoMeshSection& Section : MeshLOD0.Sections)
	{
		for (int32 i = 0; i + 2 < Section.Triangles.Num(); i += 3)
		{
			const FVector& A = Section.Vertices[Section.Triangles[i]];
			const FVector& B = Section.Vertices[Section.Triangles[i + 1]];
			const FVector& C = Section.Vertices[Section.Triangles[i + 2]];
			// UE/ProceduralMeshComponent front-face normal convention is cross(C-A, B-A).
			AvgNormalZ += FVector::CrossProduct(C - A, B - A).Z;
			++TriChecked;
		}
	}
	Check(TriChecked > 0 && AvgNormalZ > 0.0, FString::Printf(TEXT("Triangle winding faces air (avg cross Z = %.0f)"), AvgNormalZ));

	// Vertex normals must agree with the geometric winding (they drive lighting and tangent space).
	double NormalZSum = 0.0;
	double NormalDotFace = 0.0;
	int64 NormalSamples = 0;
	double ColorRSum = 0.0;
	for (const FExoMeshSection& Section : MeshLOD0.Sections)
	{
		for (const FVector& VertexNormal : Section.Normals)
		{
			NormalZSum += VertexNormal.Z;
			++NormalSamples;
		}
		for (const FLinearColor& C : Section.Colors)
		{
			ColorRSum += C.R;
		}
		for (int32 i = 0; i + 2 < Section.Triangles.Num(); i += 3)
		{
			const int32 IA = Section.Triangles[i];
			const int32 IB = Section.Triangles[i + 1];
			const int32 IC = Section.Triangles[i + 2];
			FVector FaceN = FVector::CrossProduct(Section.Vertices[IC] - Section.Vertices[IA], Section.Vertices[IB] - Section.Vertices[IA]);
			if (FaceN.Normalize())
			{
				NormalDotFace += FVector::DotProduct(Section.Normals[IA], FaceN) + FVector::DotProduct(Section.Normals[IB], FaceN) + FVector::DotProduct(Section.Normals[IC], FaceN);
			}
		}
	}
	const double AvgVertexNormalZ = NormalSamples > 0 ? NormalZSum / static_cast<double>(NormalSamples) : 0.0;
	const double AvgNormalDotFace = TriChecked > 0 ? NormalDotFace / static_cast<double>(TriChecked * 3) : 0.0;
	const double AvgColorR = NormalSamples > 0 ? ColorRSum / static_cast<double>(NormalSamples) : 0.0;
	UE_LOG(LogExoWorld, Display, TEXT("Mesh diagnostics: avg normal Z=%.3f, normal.facenormal=%.3f, avg AO=%.3f"), AvgVertexNormalZ, AvgNormalDotFace, AvgColorR);
	Check(AvgVertexNormalZ > 0.1 && AvgNormalDotFace > 0.5, TEXT("Vertex normals point toward air and agree with triangle winding"));

	// ---------------------------------------------------------------- Boundary dig + persistence
	FExoChunkData DigWest = DataA;
	FExoChunkData DigEast = East;
	const FVector BoundaryPoint(DataA.GetBoundsMaxCm().X, DataA.GetOriginCm().Y + 1600.0, DataA.GetOriginCm().Z + 1500.0);
	FExoDigOp Dig;
	Dig.Center = BoundaryPoint;
	Dig.Axis = FVector(0.0, 0.0, -1.0);
	Dig.RadiusCm = 130.0f;
	Dig.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
	Dig.Seed = 7;
	Dig.Sequence = 1;
	const bool bChangedW = FExoVoxelOps::ApplyDigOp(DigWest, Dig);
	const bool bChangedE = FExoVoxelOps::ApplyDigOp(DigEast, Dig);
	// Sample index Cells+1 of the west chunk and index 1 of the east chunk are the same world plane.
	bool bMatchAfterDig = DigWest.GetSdf(DigWest.Cells + 1, 17, 16) == DigEast.GetSdf(1, 17, 16);
	Check(bChangedW && bChangedE && bMatchAfterDig, TEXT("Dig across a chunk boundary updates both sides consistently"));
	Check(DigWest.SampleSdfCm(BoundaryPoint + FVector(-20.0, 0.0, 0.0)) > 0.0f, TEXT("Dig carves air inside the spherical volume"));

	// Collapse operations must keep seams equal too.
	DigWest = DataA;
	DigEast = East;
	FExoVoxelOps::ApplyDigOp(DigWest, Dig);
	FExoVoxelOps::ApplyDigOp(DigEast, Dig);
	const bool bDupIdempotent = !FExoVoxelOps::ApplyDigOp(DigWest, Dig);
	Check(bDupIdempotent, TEXT("Dig op replay is idempotent"));

	const FString Root = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SelfTestWorlds"));
	FExoWorldPersistence Persistence;
	FString Error;
	const bool bOpened = Persistence.Open(Root, TEXT("SelfTest"), 20261227u, 32, 100.0f, true, &Error);
	Check(bOpened, FString::Printf(TEXT("Persistence slot opens/resets (%s)"), *Error));
	TArray<FExoDigOp> OpsToSave;
	OpsToSave.Add(Dig);
	FExoDigOp Dig2 = Dig;
	Dig2.Center += FVector(40.0, 0.0, -35.0);
	Dig2.RadiusCm = 92.0f;
	Dig2.Profile = static_cast<uint8>(EExoDigProfile::Capsule);
	Dig2.LengthCm = 220.0f;
	Dig2.Sequence = 2;
	OpsToSave.Add(Dig2);
	Check(Persistence.SaveChunkOps(Coord, OpsToSave), TEXT("Chunk delta save"));
	Check(Persistence.SaveChunkOps(Coord + FIntVector(1, 0, 0), OpsToSave), TEXT("Neighbour chunk delta save"));
	TArray<FExoDigOp> Loaded;
	const bool bLoaded = Persistence.LoadChunkOps(Coord, Loaded);
	Check(bLoaded && Loaded.Num() == 2 && Loaded[1].Sequence == 2 && FMath::IsNearlyEqual(Loaded[1].RadiusCm, 92.0f) && Loaded[1].Profile == Dig2.Profile,
		TEXT("Chunk delta load round-trip"));

	// Reload from disk into freshly generated data.
	FExoChunkData Replayed;
	Generator.GenerateChunk(Coord, Replayed);
	for (const FExoDigOp& Op : Loaded)
	{
		FExoVoxelOps::ApplyDigOp(Replayed, Op);
	}
	FExoChunkData Direct;
	Generator.GenerateChunk(Coord, Direct);
	for (const FExoDigOp& Op : Loaded)
	{
		FExoVoxelOps::ApplyDigOp(Direct, Op);
	}
	Check(Replayed.Sdf == Direct.Sdf, TEXT("Regenerated chunk + saved ops equals in-memory world"));

	// Stage 2: vegetation delta persistence (v4 manifest + v_*.exov files).
	TArray<FExoVegEvent> VegSaveEvents;
	{
		FExoVegEvent Ev;
		Ev.Id = ExoVegetationId::MakeId(20261227u, Coord, 0, 3, 4, 1, 0, 0);
		Ev.ChunkCoord = Coord;
		Ev.Sequence = 1;
		Ev.Type = static_cast<uint8>(EVegEventType::Damage);
		Ev.TargetKind = static_cast<uint8>(EVegTargetKind::Tree);
		Ev.Species = static_cast<uint8>(EVegetationSpecies::Spruce);
		Ev.Cause = static_cast<uint8>(EVegRemovalCause::Chopped);
		Ev.Stage = 2;
		Ev.Health = 55.0f;
		Ev.HitHeightCm = 124.0f;
		Ev.HitYawDegrees = 31.5f;
		VegSaveEvents.Add(Ev);
		Ev.Sequence = 2;
		Ev.Type = static_cast<uint8>(EVegEventType::Fell);
		Ev.Health = 0.0f;
		Ev.FallYawDegrees = 48.0f;
		VegSaveEvents.Add(Ev);
		Ev.Sequence = 3;
		Ev.Type = static_cast<uint8>(EVegEventType::Settled);
		Ev.SetFinalTransform(FVector(1000.0, 2000.0, 300.0), 48.0f, -87.0f, 2.5f);
		VegSaveEvents.Add(Ev);
		Ev.Sequence = 4;
		Ev.Type = static_cast<uint8>(EVegEventType::ShrubRemoved);
		Ev.TargetKind = static_cast<uint8>(EVegTargetKind::Shrub);
		Ev.Species = static_cast<uint8>(EVegetationSpecies::ShrubLow);
		VegSaveEvents.Add(Ev);
	}
	Check(Persistence.SaveChunkVegEvents(Coord, VegSaveEvents), TEXT("Vegetation chunk delta save"));
	TArray<FExoVegEvent> VegLoaded;
	const bool bVegLoaded = Persistence.LoadChunkVegEvents(Coord, VegLoaded);
	bool bVegRoundTrip = bVegLoaded && VegLoaded.Num() == 4;
	if (bVegRoundTrip)
	{
		bVegRoundTrip = VegLoaded[0].Id == VegSaveEvents[0].Id && VegLoaded[0].Health == 55.0f && VegLoaded[0].Stage == 2
			&& VegLoaded[2].HasFinalTransform() && FMath::IsNearlyEqual(VegLoaded[2].FinalYawDegrees, 48.0f)
			&& VegLoaded[3].TargetKind == static_cast<uint8>(EVegTargetKind::Shrub) && VegLoaded[3].Sequence == 4;
	}
	Check(bVegRoundTrip, TEXT("Vegetation chunk delta load round-trip (damage/fell/settled/shrub events)"));

	// Reopen existing slot without reset, verify seed mismatch handling.
	FExoWorldPersistence Persistence2;
	const bool bReopen = Persistence2.Open(Root, TEXT("SelfTest"), 20261227u, 32, 100.0f, false, &Error);
	Check(bReopen && Persistence2.GetStoredSeed() == 20261227u && Persistence2.GetStoredVersion() == FExoWorldPersistence::CurrentVersion,
		TEXT("Persistence reopens existing slot and validates manifest"));
	TArray<FIntVector> SavedCoords;
	Persistence2.ListSavedChunks(SavedCoords);
	Check(SavedCoords.Num() == 2, FString::Printf(TEXT("Manifest/chunk file listing returns %d saved chunks"), SavedCoords.Num()));
	TArray<FExoVegEvent> VegReloaded;
	TArray<FIntVector> SavedVegCoords;
	Persistence2.ListSavedVegChunks(SavedVegCoords);
	const bool bVegReload = Persistence2.LoadChunkVegEvents(Coord, VegReloaded);
	Check(bVegReload && VegReloaded.Num() == 4 && SavedVegCoords.Num() == 1 && Persistence2.GetSavedVegChunkCount() == 1,
		TEXT("Persistence v4 reloads vegetation deltas and counts veg chunk files"));
	Check(Persistence2.DeleteChunkVegEvents(Coord) && Persistence2.GetSavedVegChunkCount() == 0,
		TEXT("Vegetation delta file deletion updates manifest counter"));
	FExoWorldPersistence Mismatch;
	const bool bMismatchRejected = !Mismatch.Open(Root, TEXT("SelfTest"), 999u, 32, 100.0f, false, &Error);
	Check(bMismatchRejected, TEXT("Persistence rejects opening an existing slot with another seed"));
	Persistence.Close();
	Persistence2.Close();
	IFileManager::Get().DeleteDirectory(*Root, false, true);

	// ---------------------------------------------------------------- Geology / ores over a region
	int32 LithologyCounts[static_cast<int32>(EExoMaterial::Count)] = { 0 };
	int32 OreCounts[static_cast<int32>(EExoMaterial::Count)] = { 0 };
	int32 ChunksScanned = 0;
	double GeoMs = 0.0;

	// Surface layer chunks (Z=0 -> 0..32 m) for soil/sand/stone lithology.
	for (int32 cy = -2; cy <= 2; ++cy)
	{
		for (int32 cx = -2; cx <= 2; ++cx)
		{
			FExoChunkData D;
			T0 = FPlatformTime::Seconds();
			Generator.GenerateChunk(FIntVector(cx * 3, cy * 3, 0), D);
			GeoMs += (FPlatformTime::Seconds() - T0) * 1000.0;
			++ChunksScanned;
			for (uint8 M : D.Material)
			{
				if (M < static_cast<uint8>(EExoMaterial::Count))
				{
					++LithologyCounts[M];
				}
			}
		}
	}
	// Deep layers (Z=-2..-1 -> -64..0 m) for ore bodies.
	for (int32 cz = -2; cz <= -1; ++cz)
	{
		for (int32 cy = -2; cy <= 2; ++cy)
		{
			for (int32 cx = -2; cx <= 2; ++cx)
			{
				FExoChunkData D;
				T0 = FPlatformTime::Seconds();
				Generator.GenerateChunk(FIntVector(cx * 3, cy * 3, cz), D);
				GeoMs += (FPlatformTime::Seconds() - T0) * 1000.0;
				++ChunksScanned;
				for (uint8 M : D.Material)
				{
					if (M < static_cast<uint8>(EExoMaterial::Count))
					{
						++OreCounts[M];
					}
				}
			}
		}
	}
	UE_LOG(LogExoWorld, Display, TEXT("Geology sample: %d chunks, %.1f ms/chunk"), ChunksScanned, GeoMs / FMath::Max(1, ChunksScanned));
	for (int32 i = 0; i < static_cast<int32>(EExoMaterial::Count); ++i)
	{
		UE_LOG(LogExoWorld, Display, TEXT("  material %-10s : surface %d, deep %d samples"), *FExoMaterialRegistry::GetKey(static_cast<EExoMaterial>(i)), LithologyCounts[i], OreCounts[i]);
	}
	Check(LithologyCounts[static_cast<int32>(EExoMaterial::Stone)] > 0
		&& (LithologyCounts[static_cast<int32>(EExoMaterial::Sand)] + LithologyCounts[static_cast<int32>(EExoMaterial::Soil)]) > 0,
		TEXT("Stratigraphy has soil/sand and stone"));
	int32 OresFound = 0;
	for (int32 i = static_cast<int32>(EExoMaterial::Iron); i <= static_cast<int32>(EExoMaterial::Philonite); ++i)
	{
		if (OreCounts[i] + LithologyCounts[i] > 0)
		{
			++OresFound;
		}
	}
	UE_LOG(LogExoWorld, Display, TEXT("Ore types observed in 75 surface/deep chunks: %d / 7"), OresFound);
	Check(OresFound >= 4, TEXT("Region contains multiple volumetric ore types (>= 4 of 7)"));

	// ---------------------------------------------------------------- Stability solver
	FSelfTestWorldQuery Query;
	FExoDigOp Trigger = Dig;
	Trigger.Center = FVector(0.0, 0.0, 0.0);
	const FExoStabilityResult Stability = FExoStabilitySolver::Evaluate(Query, Trigger, 6, true, 12345u);
	Check(Stability.bCollapseTriggered && (Stability.CollapseOps.Num() > 0 || Stability.DetachedCells > 0),
		FString::Printf(TEXT("Stability solver triggers collapse in an oversized cavity (%s, span %.1fm / threshold %.1fm, ops %d)"),
			*Stability.Reason, Stability.SpanMeters, Stability.ThresholdMeters, Stability.CollapseOps.Num()));
	const FExoStabilityResult NoCollapse = FExoStabilitySolver::Evaluate(Query, Trigger, 6, false, 12345u);
	Check(!NoCollapse.bCollapseTriggered, TEXT("Stability solver respects bEnableCollapses=false"));

	// ---------------------------------------------------------------- Tools + batching
	Check(FExoMiningTools::NumTools() == 5, TEXT("Five mining tool profiles registered (Pulse Borer, Wide Bore, Tunnel Cutter, Directional Drill, Pickaxe)"));
	for (int32 i = 0; i < FExoMiningTools::NumTools(); ++i)
	{
		const FExoToolSpec& Tool = FExoMiningTools::Get(i);
		const FExoDigOp ToolOp = FExoMiningTools::MakeDigOp(i, FVector(100.0, 200.0, 300.0), FVector(0.0, 0.0, 1.0), 11, 0);
		FExoDigOp Sanitized;
		FString Err;
		const bool bSan = FExoMiningTools::SanitizeClientDigOp(ToolOp, FVector(100.0, 200.0, 360.0), 520.0f, i, Sanitized, &Err);
		Check(bSan && FMath::IsNearlyEqual(Sanitized.RadiusCm, Tool.RadiusCm), FString::Printf(TEXT("Tool %d (%s) op validation passes"), i, *Tool.Name));
	}

	TArray<FExoDigOp> BatchOps;
	for (uint32 i = 1; i <= 100; ++i)
	{
		FExoDigOp Op = Dig;
		Op.Sequence = i;
		BatchOps.Add(Op);
	}
	TArray<FExoDeltaBatch> Batches;
	FExoDeltaBatcher::BuildBatches(BatchOps, 20261227u, false, 24, Batches);
	int32 SumOps = 0;
	bool bOrdered = true;
	uint32 PrevSeq = 0;
	for (const FExoDeltaBatch& B : Batches)
	{
		SumOps += B.Ops.Num();
		for (const FExoDigOp& Op : B.Ops)
		{
			bOrdered &= Op.Sequence > PrevSeq;
			PrevSeq = Op.Sequence;
		}
	}
	Check(SumOps == 100 && bOrdered && Batches.Num() >= 5, FString::Printf(TEXT("Delta batcher preserves all 100 ordered ops in %d batches"), Batches.Num()));
	TArray<FExoDigOp> Relevant;
	FExoDeltaBatcher::FilterRelevantOps(BatchOps, FIntVector(1, 0, 0), 1, 3200, Relevant);
	Check(Relevant.Num() == 100, TEXT("Relevancy filter keeps ops in nearby chunks"));

	// ---------------------------------------------------------------- Stage 2: vegetation
	{
		bool bSpeciesOk = true;
		for (int32 i = 0; i < FExoVegetationSpeciesRegistry::Num(); ++i)
		{
			const FExoSpeciesDef& Def = FExoVegetationSpeciesRegistry::GetByIndex(i);
			bSpeciesOk &= !Def.Key.IsEmpty() && !Def.DisplayName.IsEmpty() && !Def.VisualKey.IsEmpty() && Def.VariantCount >= 1
				&& Def.HeightMaxCm > Def.HeightMinCm && Def.HeightMinCm > 0.0f && Def.RadiusMinCm > 0.0f;
			if (Def.Kind == EVegetationKind::Grass)
			{
				bSpeciesOk &= Def.BaseHealth == 0.0f;
			}
			else
			{
				bSpeciesOk &= Def.BaseHealth > 0.0f;
			}
		}
		Check(bSpeciesOk && FExoVegetationSpeciesRegistry::Num() == 13, TEXT("Vegetation species registry defines all 13 species"));
		Check(FExoVegetationSpeciesRegistry::IsTree(EVegetationSpecies::Spruce) && FExoVegetationSpeciesRegistry::IsShrub(EVegetationSpecies::ShrubLow) && FExoVegetationSpeciesRegistry::IsGrass(EVegetationSpecies::GrassMeadow),
			TEXT("Vegetation species kinds classify trees/shrubs/grass"));

		// Stage 4 (Agent LF): Light Foliage mapping table — all grass/shrub species map to pack
		// meshes under /Game/Light_Foliage/Meshes, every old tree species maps to nothing, and the
		// dry palette / far derived material paths resolve under /Game/Vegetation/LF.
		{
			bool bLFMapOk = true;
			int32 LFEntries = 0;
			int32 LFGrassEntries = 0;
			int32 LFShrubEntries = 0;
			bool bHasFlowerEntry = false;
			bool bHasDryEntry = false;
			for (int32 i = 0; i < FExoVegetationSpeciesRegistry::Num(); ++i)
			{
				const EVegetationSpecies Sp = static_cast<EVegetationSpecies>(i);
				const TArray<ExoLightFoliage::FEntry> Entries = FExoVegetationRenderLibrary::GetLightFoliageEntries(Sp);
				if (FExoVegetationSpeciesRegistry::IsTree(Sp))
				{
					bLFMapOk &= Entries.Num() == 0;
					continue;
				}
				bLFMapOk &= Entries.Num() >= 2;
				for (const ExoLightFoliage::FEntry& E : Entries)
				{
					const FString MeshPath = FExoVegetationRenderLibrary::GetLightFoliageMeshPath(E);
					bLFMapOk &= MeshPath.StartsWith(TEXT("/Game/Light_Foliage/Meshes/SM_")) && FExoVegetationRenderLibrary::IsLightFoliageMesh(MeshPath) && E.EntryScale > 0.1f;
					++LFEntries;
					if (FExoVegetationSpeciesRegistry::IsGrass(Sp)) { ++LFGrassEntries; }
					if (FExoVegetationSpeciesRegistry::IsShrub(Sp)) { ++LFShrubEntries; }
					bHasFlowerEntry |= E.bFlower;
					bHasDryEntry |= E.bDryGrass;
				}
			}
			const FString GrassMat = FExoVegetationRenderLibrary::GetLightFoliageMaterialPath(TEXT("MI_Grass_04"), false, false);
			const FString DryFarMat = FExoVegetationRenderLibrary::GetLightFoliageMaterialPath(TEXT("MI_Grass_04"), true, true);
			const FString ShrubMat = FExoVegetationRenderLibrary::GetLightFoliageMaterialPath(TEXT("MI_Shrub"), false, false);
			const FString BranchMat = FExoVegetationRenderLibrary::GetLightFoliageMaterialPath(TEXT("MI_Branch"), false, true);
			bLFMapOk &= GrassMat == TEXT("/Game/Vegetation/LF/MI_LF_Grass_04.MI_LF_Grass_04");
			bLFMapOk &= DryFarMat == TEXT("/Game/Vegetation/LF/MI_LF_Dry_Grass_04_Far.MI_LF_Dry_Grass_04_Far");
			bLFMapOk &= ShrubMat == TEXT("/Game/Vegetation/LF/MI_LF_Shrub.MI_LF_Shrub");
			bLFMapOk &= BranchMat == TEXT("/Game/Vegetation/LF/MI_LF_Branch_Far.MI_LF_Branch_Far");
			bLFMapOk &= FExoVegetationRenderLibrary::GetLightFoliageMaterialPath(TEXT("MI_Unknown"), false, false).IsEmpty();
			Check(bLFMapOk && LFGrassEntries >= 12 && LFShrubEntries >= 8 && bHasFlowerEntry && bHasDryEntry,
				FString::Printf(TEXT("Light Foliage mapping covers grass/shrubs only: %d entries (%d grass, %d shrub, flower=%d, dry=%d), no old tree entries, derived MI paths resolve"), LFEntries, LFGrassEntries, LFShrubEntries, bHasFlowerEntry ? 1 : 0, bHasDryEntry ? 1 : 0));
		}

		FExoVegetationGenParams VegParams;
		VegParams.Seed = 20261227u;
		VegParams.ChunkCells = 32;
		VegParams.VoxelSizeCm = 100.0f;
		VegParams.TreeDensity = 1.0f;
		VegParams.ShrubDensity = 1.0f;
		VegParams.GrassDensity = 1.0f;

		const FVector VegSpawn = Generator.FindSpawnPointCm();
		const int32 BaseCX = FMath::FloorToInt(VegSpawn.X / 3200.0);
		const int32 BaseCY = FMath::FloorToInt(VegSpawn.Y / 3200.0);
		const int32 BaseCZ = FMath::FloorToInt(Generator.GetHeightCm(static_cast<float>(VegSpawn.X), static_cast<float>(VegSpawn.Y)) / 3200.0f);

		TSet<uint64> SeenTreeIds;
		TSet<uint64> SeenShrubIds;
		TSet<uint64> SeenGrassIds;
		int32 VegTrees = 0, VegShrubs = 0, VegGrass = 0;
		int32 DuplicateIds = 0, OwnershipBad = 0, AirBad = 0, GroundBad = 0, SurfaceChecks = 0, VegChunksWithPlants = 0;
		int32 BiomeHistogram[9] = { 0 };
		double VegTotalMs = 0.0;
		int32 VegChunks = 0;
		bool bVegDeterministic = true;
		int32 GrassSpeciesCounts[3] = { 0, 0, 0 };
		int32 ShrubSpeciesCounts[4] = { 0, 0, 0, 0 };
		int32 FlowersInGrass = 0;
		int32 MaxGrassInChunk = 0, DenseGrassChunks = 0;
		constexpr int32 DenseGrassChunkThreshold = 250; // Stage 4 Light Foliage: larger clumps, ~0.22x old count
		TArray<FVector> GrassPositions;
		GrassPositions.Reserve(20000);
		double AnchorGreenSum = 0.0, AnchorDrySum = 0.0;
		int32 AnchorGreenSamples = 0, AnchorLowGreen = 0;
		int32 ShrubsOnGreen = 0, ShrubsInLushGreen = 0, SmallShrubsInLushGreen = 0;
		// Strict-subset check (density scale): the densest generated chunk re-generated at grass
		// density 0.5 / 0.0 (larger sample than the first non-empty chunk, stable ~50 % ratio).
		bool bSubsetTested = false;
		bool bSubsetCoordValid = false;
		FIntVector SubsetCoord = FIntVector(0, 0, 0);
		int32 BestSubsetGrass = 0;
		int32 SubsetMissing = 0, SubsetFieldMismatch = 0, SubsetNotSmaller = 0, ZeroDensityViolations = 0;
		int32 SubsetFullGrass = 0, SubsetHalfGrass = 0;
		// Stage 3.2 surface coupling: per-tuft normal / embed sanity + grass-after-dig regeneration test.
		int32 GrassNormalBad = 0, GrassFloatingBad = 0;
		double GrassEmbedSum = 0.0;

		FExoChunkData VegTerrain;
		FExoChunkData VegTerrainRepeat;
		FExoVegetationChunkData VegOut;
		FExoVegetationChunkData VegOutRepeat;
		for (int32 DZ = 0; DZ <= 1; ++DZ)
		{
			for (int32 DY = -2; DY <= 2; ++DY)
			{
				for (int32 DX = -2; DX <= 2; ++DX)
				{
					const FIntVector C(BaseCX + DX, BaseCY + DY, BaseCZ + DZ);
					T0 = FPlatformTime::Seconds();
					Generator.GenerateChunk(C, VegTerrain);
					VegOut.Reset();
					FExoVegetationGenerator::GenerateChunk(C, VegTerrain, Generator, VegParams, VegOut);
					VegTotalMs += (FPlatformTime::Seconds() - T0) * 1000.0;
					++VegChunks;
					BiomeHistogram[FMath::Clamp(static_cast<int32>(VegOut.Biome), 0, 8)]++;

					if (VegChunks == 1)
					{
						// Bit-determinism across repeated generation (all layers, all fields).
						T0 = FPlatformTime::Seconds();
						Generator.GenerateChunk(C, VegTerrainRepeat);
						VegOutRepeat.Reset();
						FExoVegetationGenerator::GenerateChunk(C, VegTerrainRepeat, Generator, VegParams, VegOutRepeat);
						if (VegOut.Trees.Num() != VegOutRepeat.Trees.Num() || VegOut.Shrubs.Num() != VegOutRepeat.Shrubs.Num() || VegOut.Grass.Num() != VegOutRepeat.Grass.Num() || VegOut.Biome != VegOutRepeat.Biome)
						{
							bVegDeterministic = false;
						}
						for (int32 i = 0; i < FMath::Min(VegOut.Trees.Num(), VegOutRepeat.Trees.Num()); ++i)
						{
							const FExoTreeSpawn& A = VegOut.Trees[i];
							const FExoTreeSpawn& B = VegOutRepeat.Trees[i];
							if (A.Id != B.Id || A.Species != B.Species || A.Variant != B.Variant || !A.PosCm.Equals(B.PosCm, 0.01) || A.YawDegrees != B.YawDegrees || A.Scale != B.Scale || A.MaxHealth != B.MaxHealth)
							{
								bVegDeterministic = false;
							}
						}
						for (int32 i = 0; i < FMath::Min(VegOut.Shrubs.Num(), VegOutRepeat.Shrubs.Num()); ++i)
						{
							const FExoShrubSpawn& A = VegOut.Shrubs[i];
							const FExoShrubSpawn& B = VegOutRepeat.Shrubs[i];
							if (A.Id != B.Id || A.Species != B.Species || A.Variant != B.Variant || !A.PosCm.Equals(B.PosCm, 0.01) || A.YawDegrees != B.YawDegrees || A.Scale != B.Scale || A.RadiusCm != B.RadiusCm)
							{
								bVegDeterministic = false;
							}
						}
						for (int32 i = 0; i < FMath::Min(VegOut.Grass.Num(), VegOutRepeat.Grass.Num()); ++i)
						{
							const FExoGrassSpawn& A = VegOut.Grass[i];
							const FExoGrassSpawn& B = VegOutRepeat.Grass[i];
							if (A.Id != B.Id || A.Species != B.Species || A.Variant != B.Variant || !A.PosCm.Equals(B.PosCm, 0.01) || A.YawDegrees != B.YawDegrees || A.Scale != B.Scale || A.ColorVariation != B.ColorVariation)
							{
								bVegDeterministic = false;
							}
						}
					}

					MaxGrassInChunk = FMath::Max(MaxGrassInChunk, VegOut.Grass.Num());
					if (VegOut.Grass.Num() >= DenseGrassChunkThreshold)
					{
						++DenseGrassChunks;
					}
					if (VegOut.Trees.Num() + VegOut.Shrubs.Num() + VegOut.Grass.Num() > 0)
					{
						++VegChunksWithPlants;
					}
					for (const FExoTreeSpawn& Tree : VegOut.Trees)
					{
						++VegTrees;
						if (SeenTreeIds.Contains(Tree.Id)) { ++DuplicateIds; } else { SeenTreeIds.Add(Tree.Id); }
						// Base is embedded a few cm below the iso-surface, so it may dip slightly below a
						// chunk layer boundary; ownership is by chunk coordinate + horizontal bounds.
						if (Tree.ChunkCoord != C || Tree.PosCm.Z < C.Z * 3200.0 - 60.0 || Tree.PosCm.Z > (C.Z + 1) * 3200.0 + 60.0 || Tree.PosCm.X < C.X * 3200.0 - 2.0 || Tree.PosCm.X >= (C.X + 1) * 3200.0 + 2.0 || Tree.PosCm.Y < C.Y * 3200.0 - 2.0 || Tree.PosCm.Y >= (C.Y + 1) * 3200.0 + 2.0)
						{
							++OwnershipBad;
						}
						float UpSdf = 0.0f, DownSdf = 0.0f;
						EExoMaterial UpMat = EExoMaterial::Air, DownMat = EExoMaterial::Air;
						Generator.SampleField(Tree.PosCm + FVector(0, 0, 50.0), UpSdf, UpMat);
						Generator.SampleField(Tree.PosCm - FVector(0, 0, 55.0), DownSdf, DownMat);
						++SurfaceChecks;
						if (UpSdf <= 0.0f) { ++AirBad; }
						if (DownSdf >= 0.0f) { ++GroundBad; }
					}
					for (const FExoShrubSpawn& Shrub : VegOut.Shrubs)
					{
						++VegShrubs;
						if (SeenShrubIds.Contains(Shrub.Id)) { ++DuplicateIds; } else { SeenShrubIds.Add(Shrub.Id); }
						if (Shrub.ChunkCoord != C || Shrub.PosCm.Z < C.Z * 3200.0 - 60.0 || Shrub.PosCm.Z > (C.Z + 1) * 3200.0 + 60.0 || Shrub.PosCm.X < C.X * 3200.0 - 2.0 || Shrub.PosCm.X >= (C.X + 1) * 3200.0 + 2.0 || Shrub.PosCm.Y < C.Y * 3200.0 - 2.0 || Shrub.PosCm.Y >= (C.Y + 1) * 3200.0 + 2.0)
						{
							++OwnershipBad;
						}
						float UpSdf = 0.0f, DownSdf = 0.0f;
						EExoMaterial UpMat = EExoMaterial::Air, DownMat = EExoMaterial::Air;
						Generator.SampleField(Shrub.PosCm + FVector(0, 0, 45.0), UpSdf, UpMat);
						Generator.SampleField(Shrub.PosCm - FVector(0, 0, 50.0), DownSdf, DownMat);
						++SurfaceChecks;
						if (UpSdf <= 0.0f) { ++AirBad; }
						if (DownSdf >= 0.0f) { ++GroundBad; }
						if (Shrub.Species >= EVegetationSpecies::ShrubLow && Shrub.Species <= EVegetationSpecies::ShrubBroad)
						{
							++ShrubSpeciesCounts[static_cast<int32>(Shrub.Species) - static_cast<int32>(EVegetationSpecies::ShrubLow)];
						}
						// Shrub/grass blending: turf at the shrub's resolved surface (green/dirt ecotone).
						const float SNz = FMath::Clamp(static_cast<float>(Shrub.SurfaceNormal.Z), 0.05f, 1.0f);
						const float SSt = FMath::Sqrt(FMath::Max(0.0f, 1.0f - SNz * SNz)) / SNz;
						const ExoTurf::FSample STurf = ExoTurf::Sample(VegParams.Seed, static_cast<float>(Shrub.PosCm.X), static_cast<float>(Shrub.PosCm.Y), static_cast<float>(Shrub.PosCm.Z) + 4.0f, SSt, static_cast<uint8>(EExoMaterial::Soil));
						if (STurf.Green >= 0.35f)
						{
							++ShrubsOnGreen;
						}
						if (STurf.Green >= 0.60f)
						{
							++ShrubsInLushGreen;
							if (Shrub.Species == EVegetationSpecies::ShrubLow || Shrub.Species == EVegetationSpecies::ShrubBroad)
							{
								++SmallShrubsInLushGreen;
							}
						}
					}
					for (const FExoGrassSpawn& Grass : VegOut.Grass)
					{
						++VegGrass;
						if (SeenGrassIds.Contains(Grass.Id)) { ++DuplicateIds; } else { SeenGrassIds.Add(Grass.Id); }
						if (Grass.ChunkCoord != C || Grass.PosCm.Z < C.Z * 3200.0 - 60.0 || Grass.PosCm.Z > (C.Z + 1) * 3200.0 + 60.0 || Grass.PosCm.X < C.X * 3200.0 - 2.0 || Grass.PosCm.X >= (C.X + 1) * 3200.0 + 2.0 || Grass.PosCm.Y < C.Y * 3200.0 - 2.0 || Grass.PosCm.Y >= (C.Y + 1) * 3200.0 + 2.0)
						{
							++OwnershipBad;
						}
						if (GrassPositions.Num() < 30000)
						{
							GrassPositions.Add(Grass.PosCm);
						}
						if (Grass.Species >= EVegetationSpecies::GrassMeadow && Grass.Species <= EVegetationSpecies::GrassDry)
						{
							++GrassSpeciesCounts[static_cast<int32>(Grass.Species) - static_cast<int32>(EVegetationSpecies::GrassMeadow)];
						}
						if (Grass.Species == EVegetationSpecies::GrassMeadow && Grass.Variant == 4)
						{
							++FlowersInGrass; // Stage 4: SM_Flowers_01 decorative variant in lush meadow
						}
						// Stage 3.2: tufts follow the surface: unit normal pointing up-ish and the base sits
						// on / embedded in the ground (ResolveSurface enforces SDF(base) <= 1 cm; slope-aware
						// embed >= ~4 cm), never hovering above the terrain.
						{
							const float NLen = static_cast<float>(Grass.SurfaceNormal.Size());
							if (!(NLen > 0.99f && NLen < 1.01f) || Grass.SurfaceNormal.Z < 0.60 || Grass.SurfaceNormal.Z > 1.001)
							{
								++GrassNormalBad;
							}
							const float SdfBase = VegTerrain.SampleSdfCm(Grass.PosCm);
							if (SdfBase > 1.5f)
							{
								++GrassFloatingBad;
							}
							GrassEmbedSum += FMath::Max(0.0f, -SdfBase);
						}
						// Green->grass correlation sample (every 2nd tuft): turf at the resolved tuft anchor.
						if ((VegGrass & 1) == 0)
						{
							const ExoTurf::FSample GTurf = ExoTurf::Sample(VegParams.Seed, static_cast<float>(Grass.PosCm.X), static_cast<float>(Grass.PosCm.Y), static_cast<float>(Grass.PosCm.Z) + 3.0f, 0.12f, static_cast<uint8>(EExoMaterial::Soil));
							AnchorGreenSum += GTurf.Green;
							AnchorDrySum += GTurf.Dry;
							++AnchorGreenSamples;
							if (GTurf.Green < 0.05f)
							{
								++AnchorLowGreen;
							}
						}
					}

					if (VegOut.Grass.Num() > BestSubsetGrass)
					{
						BestSubsetGrass = VegOut.Grass.Num();
						SubsetCoord = C;
						bSubsetCoordValid = true;
					}
				}
			}
		}

		// Strict subset: lowering the density scale only removes plants; survivors keep their exact
		// IDs and fields, other layers are untouched, the kept fraction matches the scale, 0 removes all.
		if (bSubsetCoordValid)
		{
			bSubsetTested = true;
			FExoChunkData SubsetTerrain;
			Generator.GenerateChunk(SubsetCoord, SubsetTerrain);
			FExoVegetationChunkData SubsetFull;
			FExoVegetationChunkData SubsetHalf;
			FExoVegetationChunkData SubsetZero;
			FExoVegetationGenerator::GenerateChunk(SubsetCoord, SubsetTerrain, Generator, VegParams, SubsetFull);
			FExoVegetationGenParams HalfParams = VegParams;
			HalfParams.GrassDensity = 0.5f;
			FExoVegetationGenerator::GenerateChunk(SubsetCoord, SubsetTerrain, Generator, HalfParams, SubsetHalf);
			FExoVegetationGenParams ZeroParams = VegParams;
			ZeroParams.GrassDensity = 0.0f;
			ZeroParams.ShrubDensity = 0.0f;
			ZeroParams.TreeDensity = 0.0f;
			FExoVegetationGenerator::GenerateChunk(SubsetCoord, SubsetTerrain, Generator, ZeroParams, SubsetZero);

			TMap<uint64, const FExoGrassSpawn*> FullById;
			FullById.Reserve(SubsetFull.Grass.Num());
			for (const FExoGrassSpawn& G : SubsetFull.Grass)
			{
				FullById.Add(G.Id, &G);
			}
			for (const FExoGrassSpawn& G : SubsetHalf.Grass)
			{
				const FExoGrassSpawn* const* Found = FullById.Find(G.Id);
				if (!Found)
				{
					++SubsetMissing;
					continue;
				}
				const FExoGrassSpawn& F = **Found;
				if (F.Species != G.Species || F.Variant != G.Variant || !F.PosCm.Equals(G.PosCm, 0.001) || F.YawDegrees != G.YawDegrees || F.Scale != G.Scale || F.ColorVariation != G.ColorVariation || F.ChunkCoord != G.ChunkCoord)
				{
					++SubsetFieldMismatch;
				}
			}
			SubsetFullGrass = SubsetFull.Grass.Num();
			SubsetHalfGrass = SubsetHalf.Grass.Num();
			if (SubsetHalf.Grass.Num() >= SubsetFull.Grass.Num() || SubsetHalf.Trees.Num() != SubsetFull.Trees.Num() || SubsetHalf.Shrubs.Num() != SubsetFull.Shrubs.Num())
			{
				++SubsetNotSmaller;
			}
			if (SubsetHalfGrass * 100 < SubsetFullGrass * 40 || SubsetHalfGrass * 100 > SubsetFullGrass * 62)
			{
				++SubsetNotSmaller; // kept fraction should be ~scale (0.5)
			}
			if (SubsetZero.Grass.Num() + SubsetZero.Shrubs.Num() + SubsetZero.Trees.Num() != 0)
			{
				++ZeroDensityViolations;
			}
		}

		// Stage 3.2: grass follows terrain edits. Dig a sphere at a grass tuft in the densest chunk,
		// regenerate grass for the affected box on the post-dig SDF and verify: identical to a full
		// GenerateChunk on the dug terrain, bit-deterministic, no tuft floating above the new surface
		// or inside the carved air, untouched tufts outside the box keep their exact IDs.
		bool bDigTested = false;
		int32 DigNewGrass = 0, DigFloating = 0, DigInsideAir = 0, DigMismatchFull = 0, DigDeterminismBad = 0, DigDupIds = 0, DigUntouchedChanged = 0, DigLowered = 0, DigRemovedInBox = 0;
		double DigRegenMs = 0.0;
		if (bSubsetCoordValid)
		{
			FExoChunkData DugTerrain;
			Generator.GenerateChunk(SubsetCoord, DugTerrain);
			FExoVegetationChunkData Before;
			FExoVegetationGenerator::GenerateChunk(SubsetCoord, DugTerrain, Generator, VegParams, Before);
			if (Before.Grass.Num() > 0)
			{
				const double Extent = 3200.0;
				const double CenterX = (static_cast<double>(SubsetCoord.X) + 0.5) * Extent;
				const double CenterY = (static_cast<double>(SubsetCoord.Y) + 0.5) * Extent;
				int32 TargetIndex = 0;
				double BestDistSq = 1.0e30;
				for (int32 i = 0; i < Before.Grass.Num(); ++i)
				{
					const double Dx = Before.Grass[i].PosCm.X - CenterX;
					const double Dy = Before.Grass[i].PosCm.Y - CenterY;
					const double DSq = Dx * Dx + Dy * Dy;
					if (DSq < BestDistSq)
					{
						BestDistSq = DSq;
						TargetIndex = i;
					}
				}
				const FExoGrassSpawn Target = Before.Grass[TargetIndex];
				FExoDigOp DigOp;
				DigOp.Center = Target.PosCm + FVector(0, 0, 10.0);
				DigOp.RadiusCm = 260.0f;
				DigOp.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
				if (FExoVoxelOps::ApplyDigOp(DugTerrain, DigOp))
				{
					bDigTested = true;
					FVector DigMin;
					FVector DigMax;
					FExoVoxelOps::GetDigBoundsCm(DigOp, DigMin, DigMax);
					const FBox2D Box(
						FVector2D(static_cast<float>(DigMin.X) - 250.0f, static_cast<float>(DigMin.Y) - 250.0f),
						FVector2D(static_cast<float>(DigMax.X) + 250.0f, static_cast<float>(DigMax.Y) + 250.0f));
					auto InBox = [&Box, &VegParams](const FExoGrassSpawn& G)
					{
						double AX = 0.0, AY = 0.0;
						FExoVegetationGenerator::GetGrassCellAnchor(VegParams.Seed, G.CellX, G.CellY, AX, AY);
						return AX >= static_cast<double>(Box.Min.X) && AX <= static_cast<double>(Box.Max.X)
							&& AY >= static_cast<double>(Box.Min.Y) && AY <= static_cast<double>(Box.Max.Y);
					};
					TArray<FExoGrassSpawn> NewGrass;
					TArray<FExoGrassSpawn> NewGrassRepeat;
					const double TDig0 = FPlatformTime::Seconds();
					FExoVegetationGenerator::GenerateGrassCellsForChunk(SubsetCoord, DugTerrain, Generator, VegParams, Box, NewGrass);
					DigRegenMs = (FPlatformTime::Seconds() - TDig0) * 1000.0;
					FExoVegetationGenerator::GenerateGrassCellsForChunk(SubsetCoord, DugTerrain, Generator, VegParams, Box, NewGrassRepeat);
					DigNewGrass = NewGrass.Num();
					if (NewGrass.Num() != NewGrassRepeat.Num())
					{
						++DigDeterminismBad;
					}
					for (int32 i = 0; i < FMath::Min(NewGrass.Num(), NewGrassRepeat.Num()); ++i)
					{
						const FExoGrassSpawn& A = NewGrass[i];
						const FExoGrassSpawn& B = NewGrassRepeat[i];
						if (A.Id != B.Id || A.Species != B.Species || A.Variant != B.Variant || !A.PosCm.Equals(B.PosCm, 0.001) || !A.SurfaceNormal.Equals(B.SurfaceNormal, 0.0001) || A.YawDegrees != B.YawDegrees || A.Scale != B.Scale || A.ColorVariation != B.ColorVariation)
						{
							++DigDeterminismBad;
						}
					}
					// Must equal a full GenerateChunk on the dug terrain (same IDs / fields for the box cells).
					FExoVegetationChunkData DugFull;
					FExoVegetationGenerator::GenerateChunk(SubsetCoord, DugTerrain, Generator, VegParams, DugFull);
					TMap<uint64, const FExoGrassSpawn*> FullInBox;
					TSet<uint64> OldOutsideIds;
					for (const FExoGrassSpawn& G : Before.Grass)
					{
						if (!InBox(G))
						{
							OldOutsideIds.Add(G.Id);
						}
					}
					DigRemovedInBox = Before.Grass.Num() - OldOutsideIds.Num();
					for (const FExoGrassSpawn& G : DugFull.Grass)
					{
						if (InBox(G))
						{
							FullInBox.Add(G.Id, &G);
						}
						else if (!OldOutsideIds.Contains(G.Id))
						{
							++DigUntouchedChanged; // outside-box grass changed after the dig (should be none)
						}
					}
					int32 OldOutsideInFull = 0;
					for (const FExoGrassSpawn& G : DugFull.Grass)
					{
						if (!InBox(G) && OldOutsideIds.Contains(G.Id))
						{
							++OldOutsideInFull;
						}
					}
					DigUntouchedChanged += FMath::Abs(OldOutsideInFull - OldOutsideIds.Num());
					if (FullInBox.Num() != NewGrass.Num())
					{
						++DigMismatchFull;
					}
					for (const FExoGrassSpawn& G : NewGrass)
					{
						if (OldOutsideIds.Contains(G.Id))
						{
							++DigDupIds;
						}
						const FExoGrassSpawn* const* Found = FullInBox.Find(G.Id);
						if (!Found)
						{
							++DigMismatchFull;
						}
						else
						{
							const FExoGrassSpawn& F = **Found;
							if (F.Species != G.Species || F.Variant != G.Variant || !F.PosCm.Equals(G.PosCm, 0.001) || !F.SurfaceNormal.Equals(G.SurfaceNormal, 0.0001) || F.YawDegrees != G.YawDegrees || F.Scale != G.Scale || F.ColorVariation != G.ColorVariation || F.ChunkCoord != G.ChunkCoord)
							{
								++DigMismatchFull;
							}
						}
						if (DugTerrain.SampleSdfCm(G.PosCm) > 1.5f)
						{
							++DigFloating; // base must be on / embedded in the new terrain, not in air
						}
						if (FExoVoxelOps::DigShapeSignedDistanceCm(G.PosCm, DigOp) > 0.5f)
						{
							++DigInsideAir; // no tuft anchored inside the carved cavity air
						}
						const double Dx = G.PosCm.X - Target.PosCm.X;
						const double Dy = G.PosCm.Y - Target.PosCm.Y;
						if (Dx * Dx + Dy * Dy < 120.0 * 120.0 && G.PosCm.Z < Target.PosCm.Z - 30.0)
						{
							++DigLowered; // tufts regrown on the crater floor now sit below the old surface
						}
					}
				}
			}
		}

		// Green->grass correlation over random soil surface points in the central 2x2 chunk area:
		// mean Green at grass anchors vs random soil, and 250 cm quadrat tuft counts on lush vs bare ground.
		uint32 RandState = 0x5eed1234u;
		auto NextRand01 = [&RandState]() -> float
		{
			RandState ^= RandState << 13;
			RandState ^= RandState >> 17;
			RandState ^= RandState << 5;
			return static_cast<float>(RandState & 0x00ffffffu) * (1.0f / 16777216.0f);
		};
		const int32 NumRandomPoints = 400;
		double RandGreenSum = 0.0;
		int32 RandSamples = 0;
		double LushQuadratSum = 0.0, MidQuadratSum = 0.0, BareQuadratSum = 0.0;
		int32 NumLushQuads = 0, NumMidQuads = 0, NumBareQuads = 0;
		const double QuadratR2 = 250.0 * 250.0;
		for (int32 K = 0; K < NumRandomPoints; ++K)
		{
			const float RX = (static_cast<float>(BaseCX) - 0.3f + NextRand01() * 1.6f) * 3200.0f;
			const float RY = (static_cast<float>(BaseCY) - 0.3f + NextRand01() * 1.6f) * 3200.0f;
			const float RZ = Generator.GetHeightCm(RX, RY);
			const ExoTurf::FSample RTurf = ExoTurf::Sample(VegParams.Seed, RX, RY, RZ, 0.05f, static_cast<uint8>(EExoMaterial::Soil));
			RandGreenSum += RTurf.Green;
			++RandSamples;
			int32 Tufts = 0;
			for (const FVector& GP : GrassPositions)
			{
				const double Dx = GP.X - static_cast<double>(RX);
				const double Dy = GP.Y - static_cast<double>(RY);
				if (Dx * Dx + Dy * Dy <= QuadratR2)
				{
					++Tufts;
				}
			}
			if (RTurf.Green >= 0.80f)
			{
				LushQuadratSum += Tufts;
				++NumLushQuads;
			}
			else if (RTurf.Green >= 0.30f)
			{
				MidQuadratSum += Tufts;
				++NumMidQuads;
			}
			else if (RTurf.Green < 0.03f)
			{
				BareQuadratSum += Tufts;
				++NumBareQuads;
			}
		}
		const double GrassAnchorGreen = AnchorGreenSum / FMath::Max(1, AnchorGreenSamples);
		const double GrassAnchorDry = AnchorDrySum / FMath::Max(1, AnchorGreenSamples);
		const double RandomGreen = RandGreenSum / FMath::Max(1, RandSamples);
		const double LushQuadratMean = LushQuadratSum / FMath::Max(1, NumLushQuads);
		const double MidQuadratMean = MidQuadratSum / FMath::Max(1, NumMidQuads);
		const double BareQuadratMean = BareQuadratSum / FMath::Max(1, NumBareQuads);
		const double LowGreenFraction = static_cast<double>(AnchorLowGreen) / FMath::Max(1, AnchorGreenSamples);

		UE_LOG(LogExoWorld, Display, TEXT("Vegetation sample: %d chunks, %.2f ms/chunk avg, trees %d, shrubs %d, grass %d (max/chunk %d, chunks>=1000 %d); ownership errors %d, air violations %d, ground violations %d (checks %d)"),
			VegChunks, VegTotalMs / FMath::Max(1, VegChunks), VegTrees, VegShrubs, VegGrass, MaxGrassInChunk, DenseGrassChunks, OwnershipBad, AirBad, GroundBad, SurfaceChecks);
		UE_LOG(LogExoWorld, Display, TEXT("Vegetation green correlation: grass anchors %d mean Green %.3f (Dry %.3f, Green<0.05: %d = %.1f%%) vs random soil points %d mean Green %.3f | 250cm quadrats: lush(>=0.8) %.2f tufts (n=%d), mid %.2f (n=%d), bare(<0.03) %.2f (n=%d)"),
			AnchorGreenSamples, GrassAnchorGreen, GrassAnchorDry, AnchorLowGreen, LowGreenFraction * 100.0, RandSamples, RandomGreen, LushQuadratMean, NumLushQuads, MidQuadratMean, NumMidQuads, BareQuadratMean, NumBareQuads);
		UE_LOG(LogExoWorld, Display, TEXT("Vegetation mixing: grass meadow/tall/dry %d/%d/%d (flowers %d) | shrubs low/thicket/tall/broad %d/%d/%d/%d, on green(>=0.35) %d, in lush(>=0.6) %d (small %d) | density subset: full %d, half %d grass"),
			GrassSpeciesCounts[0], GrassSpeciesCounts[1], GrassSpeciesCounts[2], FlowersInGrass, ShrubSpeciesCounts[0], ShrubSpeciesCounts[1], ShrubSpeciesCounts[2], ShrubSpeciesCounts[3],
			ShrubsOnGreen, ShrubsInLushGreen, SmallShrubsInLushGreen, SubsetFullGrass, SubsetHalfGrass);

		Check(VegTrees == 0 && VegShrubs > 0 && VegGrass > 0, FString::Printf(TEXT("Old tree layer disabled: 0 trees generated; shrubs %d and grass %d around the spawn region"), VegShrubs, VegGrass));
		Check(DuplicateIds == 0, FString::Printf(TEXT("Vegetation IDs are unique across chunks (duplicates %d)"), DuplicateIds));
		Check(OwnershipBad == 0, FString::Printf(TEXT("Every plant belongs to exactly one owning chunk/surface layer (violations %d)"), OwnershipBad));
		Check(AirBad == 0 && GroundBad == 0 && SurfaceChecks > 0, FString::Printf(TEXT("Shrubs sit on the real SDF surface, not in air or underground (air %d, ground %d of %d)"), AirBad, GroundBad, SurfaceChecks));
		Check(bVegDeterministic, TEXT("Vegetation generation is bit-deterministic across repeated calls (shrubs, grass)"));
		Check(VegTrees == 0, FString::Printf(TEXT("Spawn region contains no old tree spawns (%d trees over 50 candidate layers; new trees are Agent ALDER's Trees/ system)"), VegTrees));
		Check(VegGrass > 1500 && MaxGrassInChunk >= 250 && DenseGrassChunks >= 2, FString::Printf(TEXT("Dense Light Foliage grass cover exists in open ground (%d clumps, max %d/chunk, %d dense chunks >= %d)"), VegGrass, MaxGrassInChunk, DenseGrassChunks, DenseGrassChunkThreshold));
		Check(GrassSpeciesCounts[0] > 0 && GrassSpeciesCounts[1] > 0 && GrassSpeciesCounts[2] > 0 && FlowersInGrass > 0, FString::Printf(TEXT("Grass species mix keeps meadow/tall/dry grasses present with sparse decorative flowers (%d/%d/%d, flowers %d)"), GrassSpeciesCounts[0], GrassSpeciesCounts[1], GrassSpeciesCounts[2], FlowersInGrass));
		Check(AnchorGreenSamples > 300 && GrassAnchorGreen > 0.65 && GrassAnchorGreen > RandomGreen + 0.15 && LowGreenFraction < 0.08,
			FString::Printf(TEXT("Grass follows green ground: anchor Green %.3f vs random soil %.3f, only %.1f%% of tufts on bare ground (Green<0.05)"), GrassAnchorGreen, RandomGreen, LowGreenFraction * 100.0));
		Check(NumLushQuads >= 20 && NumBareQuads >= 20 && LushQuadratMean >= 1.0 && BareQuadratMean <= 0.35 && LushQuadratMean > BareQuadratMean * 4.0,
			FString::Printf(TEXT("Lush green ground is densely grassed while bare brown soil is nearly empty (250cm quadrats: %.2f vs %.2f clumps)"), LushQuadratMean, BareQuadratMean));
		Check(bSubsetTested && SubsetMissing == 0 && SubsetFieldMismatch == 0 && SubsetNotSmaller == 0 && ZeroDensityViolations == 0 && SubsetHalfGrass > 0 && SubsetHalfGrass < SubsetFullGrass,
			FString::Printf(TEXT("Density scale is a strict subset: grass density 0.5 keeps %d of %d tufts identically, scale 0 removes all (missing %d, mismatched %d)"), SubsetHalfGrass, SubsetFullGrass, SubsetMissing, SubsetFieldMismatch));
		Check(VegShrubs > 40 && ShrubsOnGreen * 4 >= VegShrubs && ShrubsInLushGreen > 0 && SmallShrubsInLushGreen * 3 >= ShrubsInLushGreen,
			FString::Printf(TEXT("Small shrubs blend into green grass (shrubs %d, on green %d, in lush green %d with %d low/broad small shrubs)"), VegShrubs, ShrubsOnGreen, ShrubsInLushGreen, SmallShrubsInLushGreen));
		const double GrassEmbedMean = GrassEmbedSum / FMath::Max(1, VegGrass);
		UE_LOG(LogExoWorld, Display, TEXT("Vegetation surface coupling: tufts %d, mean embed below surface %.2f cm, normal bad %d, floating %d | dig test: regen %.2f ms, box tufts %d (removed %d), lowered %d, floating %d, in-air %d, full-mismatch %d, determinism %d, dup %d, untouched-changed %d"),
			VegGrass, GrassEmbedMean, GrassNormalBad, GrassFloatingBad, DigRegenMs, DigNewGrass, DigRemovedInBox, DigLowered, DigFloating, DigInsideAir, DigMismatchFull, DigDeterminismBad, DigDupIds, DigUntouchedChanged);
		Check(GrassNormalBad == 0 && GrassFloatingBad == 0 && GrassEmbedMean > 3.0,
			FString::Printf(TEXT("Grass tufts follow the terrain surface: unit normals and embedded bases (normal bad %d, floating %d, mean embed %.2f cm)"), GrassNormalBad, GrassFloatingBad, GrassEmbedMean));
		Check(bDigTested && DigNewGrass > 0 && DigFloating == 0 && DigInsideAir == 0 && DigMismatchFull == 0 && DigDeterminismBad == 0 && DigDupIds == 0 && DigUntouchedChanged == 0,
			FString::Printf(TEXT("Grass re-couples to the terrain after digging: %d tufts regenerated in %.2f ms, identical to full generation, none floating/in air, untouched IDs kept (mismatch %d, det %d, dup %d, changed %d)"), DigNewGrass, DigRegenMs, DigMismatchFull, DigDeterminismBad, DigDupIds, DigUntouchedChanged));

		// Event batching / relevancy
		TArray<FExoVegEvent> VegEvents;
		for (uint32 i = 1; i <= 40; ++i)
		{
			FExoVegEvent Ev;
			Ev.Id = 100000ULL + i;
			Ev.ChunkCoord = FIntVector(static_cast<int32>((i - 1) % 5), 0, static_cast<int32>((i - 1) / 5) % 4);
			Ev.Sequence = i;
			Ev.Type = (i % 3 == 0) ? static_cast<uint8>(EVegEventType::Fell) : static_cast<uint8>(EVegEventType::Damage);
			Ev.TargetKind = static_cast<uint8>(EVegTargetKind::Tree);
			Ev.Health = 100.0f - static_cast<float>(i);
			VegEvents.Add(Ev);
		}
		TArray<FExoVegEventBatch> VegBatches;
		FExoVegBatcher::BuildBatches(VegEvents, 20261227u, false, 32, VegBatches);
		int32 VegBatchSum = 0;
		bool bVegBatchOrdered = true;
		uint32 PrevVegSeq = 0;
		for (const FExoVegEventBatch& B : VegBatches)
		{
			VegBatchSum += B.Events.Num();
			bVegBatchOrdered &= B.Events.Num() > 0 && B.Events.Num() <= FExoVegBatcher::BudgetedEventsPerBatch && FExoVegBatcher::EstimateBatchBytes(B) <= FExoVegBatcher::BatchByteBudget;
			for (const FExoVegEvent& Ev : B.Events)
			{
				bVegBatchOrdered &= Ev.Sequence > PrevVegSeq;
				PrevVegSeq = Ev.Sequence;
			}
		}
		Check(VegBatchSum == 40 && bVegBatchOrdered && VegBatches.Num() == 4, FString::Printf(TEXT("Vegetation event batcher packs 40 ordered events into %d bounded batches"), VegBatches.Num()));
		TArray<FExoVegEvent> VegRelevant;
		FExoVegBatcher::FilterRelevantEvents(VegEvents, FIntVector(2, 0, 1), 1, VegRelevant);
		Check(VegRelevant.Num() > 0 && VegRelevant.Num() < VegEvents.Num(), FString::Printf(TEXT("Vegetation relevancy filter keeps %d of %d events for a nearby chunk"), VegRelevant.Num(), VegEvents.Num()));
	}

	// ---------------------------------------------------------------- Tools / spawn
	const FVector Spawn = Generator.FindSpawnPointCm();
	const float SpawnHeight = Generator.GetHeightCm(static_cast<float>(Spawn.X), static_cast<float>(Spawn.Y));
	Check(Spawn.Z > SpawnHeight + 40.0f && Spawn.Z < SpawnHeight + 400.0f, FString::Printf(TEXT("Spawn point above terrain (spawn Z %.0f, ground %.0f)"), Spawn.Z, SpawnHeight));
	const FExoSurfaceSample Surface = Generator.SampleSurface(static_cast<float>(Spawn.X), static_cast<float>(Spawn.Y));
	UE_LOG(LogExoWorld, Display, TEXT("Spawn biome: %s, height %.1fm"), *Surface.Biome.ToString(), SpawnHeight / 100.0f);

	// ---------------------------------------------------------------- Stage 3: hydrology (Agent A3)
	{
		using namespace ExoHydrology;
		const uint32 HydroSeed = Generator.GetSeed();

		const FString Algo = DescribeAlgorithm();
		Check(Algo.Contains(TEXT("256 m")) && Algo.Contains(TEXT("Stream")) && Algo.Contains(TEXT("River")) && Algo.Contains(TEXT("Lake")),
			TEXT("Hydrology algorithm description lists tile size, thresholds and body types"));

		// 5 x 5 chunks (160 m x 160 m) around the spawn chunk.
		const int32 HydroBaseCX = FMath::FloorToInt(static_cast<float>(Spawn.X) / 3200.0f);
		const int32 HydroBaseCY = FMath::FloorToInt(static_cast<float>(Spawn.Y) / 3200.0f);
		const int32 HydroMinCX = HydroBaseCX * 32 - 64;
		const int32 HydroMinCY = HydroBaseCY * 32 - 64;
		const int32 HydroSpan = 160;
		const int32 STX = FMath::FloorToInt(static_cast<float>(Spawn.X) / TileSizeCm);
		const int32 STY = FMath::FloorToInt(static_cast<float>(Spawn.Y) / TileSizeCm);

		auto SameSample = [](const FExoHydroSample& A, const FExoHydroSample& B) -> bool
		{
			return A.Type == B.Type && A.SurfaceZcm == B.SurfaceZcm && A.BedZcm == B.BedZcm && A.RegionId == B.RegionId
				&& A.FlowSpeedCmS == B.FlowSpeedCmS && A.DepthCm == B.DepthCm && A.FlowDir.X == B.FlowDir.X && A.FlowDir.Y == B.FlowDir.Y;
		};

		// Determinism sample set: 64 points straddling the world tile edge X = 25600 cm + 64 points near spawn.
		TArray<FVector2D> DetPoints;
		TArray<FExoHydroSample> DetBefore;
		for (int32 k = 0; k < 64; ++k)
		{
			DetPoints.Add(FVector2D(25600.0f + ((k & 1) ? 60.0f : -60.0f), static_cast<float>(k) * 397.0f - 3000.0f));
			DetPoints.Add(FVector2D(static_cast<float>(Spawn.X) + static_cast<float>((k * 173) % 3100) - 1550.0f, static_cast<float>(Spawn.Y) + static_cast<float>((k * 271) % 3100) - 1550.0f));
		}
		for (const FVector2D& P : DetPoints)
		{
			DetBefore.Add(SampleColumn(HydroSeed, static_cast<float>(P.X), static_cast<float>(P.Y)));
		}
		bool bImmediateDet = true;
		for (int32 k = 0; k < DetPoints.Num(); ++k)
		{
			const FExoHydroSample S2 = SampleColumn(HydroSeed, static_cast<float>(DetPoints[k].X), static_cast<float>(DetPoints[k].Y));
			bImmediateDet &= SameSample(DetBefore[k], S2);
		}

		// 1 m cell scan of the 5x5 chunk area: coverage, sample sanity, baseline fill / wetness, river candidates.
		int32 HydroWater = 0, HydroFlow = 0, HydroLake = 0, HydroFall = 0, HydroStream = 0, HydroRiver = 0;
		int32 FillChecked = 0, FillBad = 0, WetBad = 0, DryBad = 0, SampleBad = 0;
		int32 RiverCandCount = 0;
		FIntVector RiverCandCell[8];
		FExoHydroSample RiverCandSample[8];
		float RiverCandX[8];
		float RiverCandY[8];
		for (int32 cy = HydroMinCY; cy < HydroMinCY + HydroSpan; ++cy)
		{
			for (int32 cx = HydroMinCX; cx < HydroMinCX + HydroSpan; ++cx)
			{
				const FIntVector Cell(cx, cy, 0);
				const FExoHydroSample S = GetCellSample(HydroSeed, Cell);
				if (S.Type == EExoWaterBody::None)
				{
					// Dry column: baseline fill is 0, no surface elevation, no water cell flags.
					if (((cx * 7 + cy * 13) & 63) == 0)
					{
						const float DryX = cx * 100.0f + 50.0f;
						const float DryY = cy * 100.0f + 50.0f;
						const int32 DryZ = FMath::FloorToInt(Generator.GetHeightCm(DryX, DryY) / 100.0f);
						if (GetBaselineFill(HydroSeed, FIntVector(cx, cy, DryZ)) != 0.0f || GetBaselineSurfaceZ(HydroSeed, DryX, DryY) > -1.0e8f
							|| IsBaselineWaterCell(HydroSeed, FIntVector(cx, cy, DryZ)) || SampleColumn(HydroSeed, DryX, DryY).Type != EExoWaterBody::None)
						{
							++DryBad;
						}
					}
					continue;
				}
				++HydroWater;
				const bool bFlowing = S.Type != EExoWaterBody::Lake;
				if (bFlowing)
				{
					++HydroFlow;
					if (S.Type == EExoWaterBody::Stream) { ++HydroStream; }
					else if (S.Type == EExoWaterBody::River) { ++HydroRiver; }
					else { ++HydroFall; }
				}
				else
				{
					++HydroLake;
				}
				if (!(S.BedZcm < S.SurfaceZcm && S.DepthCm > 0.0f && S.RegionId != 0 && FMath::IsFinite(S.SurfaceZcm) && FMath::IsFinite(S.BedZcm)
					&& (bFlowing ? (S.FlowSpeedCmS >= 20.0f && S.FlowSpeedCmS <= 250.0f) : S.FlowSpeedCmS == 0.0f)))
				{
					++SampleBad;
				}
				if (S.Type == EExoWaterBody::River && S.DepthCm >= 55.0f && RiverCandCount < 8)
				{
					RiverCandCell[RiverCandCount] = Cell;
					RiverCandSample[RiverCandCount] = S;
					RiverCandX[RiverCandCount] = cx * 100.0f + 50.0f;
					RiverCandY[RiverCandCount] = cy * 100.0f + 50.0f;
					++RiverCandCount;
				}
				if (HydroWater <= 600)
				{
					const float X = cx * 100.0f + 50.0f;
					const float Y = cy * 100.0f + 50.0f;
					const int32 Zs = FMath::FloorToInt(S.SurfaceZcm / 100.0f);
					FExoHydroSample OutS;
					const float FillMid = GetBaselineFill(HydroSeed, FIntVector(cx, cy, Zs), &OutS);
					const float ExpMid = FMath::Clamp((S.SurfaceZcm - Zs * 100.0f) / 100.0f, 0.0f, 1.0f);
					const bool bMidOk = FMath::IsNearlyEqual(FillMid, ExpMid, 1.0e-4f) && OutS.Type == S.Type && FMath::IsNearlyEqual(OutS.SurfaceZcm, S.SurfaceZcm, 1.0e-3f);
					const bool bBelowOk = FMath::IsNearlyEqual(GetBaselineFill(HydroSeed, FIntVector(cx, cy, Zs - 1)), 1.0f, 1.0e-4f);
					const bool bAboveOk = GetBaselineFill(HydroSeed, FIntVector(cx, cy, Zs + 1)) == 0.0f && !IsBaselineWaterCell(HydroSeed, FIntVector(cx, cy, Zs + 1));
					const bool bWaterOk = (FillMid > 0.02f) ? IsBaselineWaterCell(HydroSeed, FIntVector(cx, cy, Zs)) : true;
					const bool bSurfaceZOk = FMath::IsNearlyEqual(GetBaselineSurfaceZ(HydroSeed, X, Y), S.SurfaceZcm, 1.0e-2f);
					++FillChecked;
					if (!(bMidOk && bBelowOk && bAboveOk && bWaterOk && bSurfaceZOk)) { ++FillBad; }
					const float WetBelow = GetBaselineWetness(HydroSeed, X, Y, S.SurfaceZcm - 20.0f);
					const float WetAbove = GetBaselineWetness(HydroSeed, X, Y, S.SurfaceZcm + 80.0f);
					if (!(FMath::IsNearlyEqual(WetBelow, 1.0f, 1.0e-4f) && WetAbove == 0.0f)) { ++WetBad; }
				}
			}
		}
		const float HydroCoveragePct = 100.0f * static_cast<float>(HydroWater) / static_cast<float>(HydroSpan * HydroSpan);
		UE_LOG(LogExoWorld, Display, TEXT("Hydrology 1 m scan (5x5 chunks = 160 m x 160 m): water %d cells = %.2f%% (stream %d, river %d, waterfall %d, lake %d); sample bad %d, fill checks %d bad %d, wetness bad %d, dry bad %d"),
			HydroWater, HydroCoveragePct, HydroStream, HydroRiver, HydroFall, HydroLake, SampleBad, FillChecked, FillBad, WetBad, DryBad);
		Check(HydroWater > 120 && HydroFlow > 30, FString::Printf(TEXT("Rivers/streams exist near spawn (%d water cells = %.2f%% of 160 m x 160 m, %d flowing)"), HydroWater, HydroCoveragePct, HydroFlow));
		Check(SampleBad == 0 && FillChecked > 100 && FillBad == 0 && WetBad == 0 && DryBad == 0,
			FString::Printf(TEXT("Hydrology samples sane: bed < surface, depth > 0, flow speed 20..250 cm/s, stable region ids; fill = clamp((surface - cell bottom)/100), dry columns empty (%d columns, sample bad %d, fill bad %d, wetness %d, dry %d)"),
				FillChecked, SampleBad, FillBad, WetBad, DryBad));

		// D8 validation on the 3x3 tiles around the spawn tile: no uphill links, surface below terrain, flat lakes.
		FFlowValidation FlowSum;
		for (int32 ty = STY - 1; ty <= STY + 1; ++ty)
		{
			for (int32 tx = STX - 1; tx <= STX + 1; ++tx)
			{
				FFlowValidation V;
				DebugValidateTile(HydroSeed, tx, ty, V);
				FlowSum.CheckedLinks += V.CheckedLinks;
				FlowSum.UphillLinks += V.UphillLinks;
				FlowSum.MaxUphillCm = FMath::Max(FlowSum.MaxUphillCm, V.MaxUphillCm);
				FlowSum.FreeboardViolations += V.FreeboardViolations;
				FlowSum.MaxFreeboardOverCm = FMath::Max(FlowSum.MaxFreeboardOverCm, V.MaxFreeboardOverCm);
				FlowSum.BedAboveSurface += V.BedAboveSurface;
				FlowSum.LakeLevelSteps += V.LakeLevelSteps;
				FlowSum.MaxLakeLevelStepCm = FMath::Max(FlowSum.MaxLakeLevelStepCm, V.MaxLakeLevelStepCm);
				FlowSum.WaterCells += V.WaterCells;
				FlowSum.FlowCells += V.FlowCells;
			}
		}
		Check(FlowSum.CheckedLinks > 20 && FlowSum.UphillLinks == 0 && FlowSum.BedAboveSurface == 0,
			FString::Printf(TEXT("River flow never goes uphill along D8 links and beds stay below surfaces (%d links, uphill %d, max %.3f cm, bed errors %d)"),
				FlowSum.CheckedLinks, FlowSum.UphillLinks, FlowSum.MaxUphillCm, FlowSum.BedAboveSurface));
		Check(FlowSum.WaterCells > 0 && FlowSum.FreeboardViolations == 0 && FlowSum.LakeLevelSteps == 0,
			FString::Printf(TEXT("River surfaces stay below local terrain and lake bodies are flat (%d water cells, freeboard violations %d, lake steps %d)"),
				FlowSum.WaterCells, FlowSum.FreeboardViolations, FlowSum.LakeLevelSteps));

		// Lakes within ~2 km of spawn: tile stats, CollectLakesInBox determinism and detailed depth / radius info.
		int32 LakeCells2K = 0, TilesWithLake = 0, LakeBodies2K = 0;
		for (int32 ty = STY - 3; ty <= STY + 3; ++ty)
		{
			for (int32 tx = STX - 3; tx <= STX + 3; ++tx)
			{
				FTileStats TS;
				DebugGetTileStats(HydroSeed, tx, ty, TS);
				LakeCells2K += TS.LakeCells;
				LakeBodies2K += TS.LakeBodies;
				TilesWithLake += TS.LakeCells > 0 ? 1 : 0;
			}
		}
		const FBox2D LakeBox(FVector2D(Spawn.X - 100000.0, Spawn.Y - 100000.0), FVector2D(Spawn.X + 100000.0, Spawn.Y + 100000.0));
		TArray<FDebugLake> LakesA, LakesB;
		CollectLakesInBox(HydroSeed, LakeBox, LakesA);
		CollectLakesInBox(HydroSeed, LakeBox, LakesB);
		bool bLakesDet = LakesA.Num() == LakesB.Num() && LakesA.Num() == LakesB.Num();
		float MaxLakeRadius = 0.0f;
		for (int32 k = 0; k < LakesA.Num() && k < LakesB.Num(); ++k)
		{
			bLakesDet &= LakesA[k].CenterCm == LakesB[k].CenterCm && LakesA[k].RadiusCm == LakesB[k].RadiusCm && LakesA[k].SurfaceZcm == LakesB[k].SurfaceZcm
				&& LakeBox.IsInside(LakesA[k].CenterCm) && LakesA[k].RadiusCm > 0.0f;
			MaxLakeRadius = FMath::Max(MaxLakeRadius, LakesA[k].RadiusCm);
		}
		TArray<FDebugLakeInfo> LakeInfos;
		DebugCollectLakeInfos(HydroSeed, LakeBox, LakeInfos);
		float MaxLakeDepth2K = 0.0f;
		float MaxDeepLakeRadius = 0.0f;
		int32 DeepLakeCount = 0;
		float NearestLakeDistCm = 1.0e30f;
		float NearestDeepDistCm = 1.0e30f;
		FDebugLakeInfo NearestLake;
		FDebugLakeInfo NearestDeepLake;
		for (const FDebugLakeInfo& L : LakeInfos)
		{
			const float Dx = static_cast<float>(L.CenterCm.X - Spawn.X);
			const float Dy = static_cast<float>(L.CenterCm.Y - Spawn.Y);
			const float Dist = FMath::Sqrt(Dx * Dx + Dy * Dy);
			MaxLakeDepth2K = FMath::Max(MaxLakeDepth2K, L.MaxDepthCm);
			if (Dist < NearestLakeDistCm)
			{
				NearestLakeDistCm = Dist;
				NearestLake = L;
			}
			if (L.MaxDepthCm >= 600.0f)
			{
				++DeepLakeCount;
				MaxDeepLakeRadius = FMath::Max(MaxDeepLakeRadius, L.RadiusCm);
				if (Dist < NearestDeepDistCm)
				{
					NearestDeepDistCm = Dist;
					NearestDeepLake = L;
				}
			}
		}
		UE_LOG(LogExoWorld, Display, TEXT("Hydrology lakes (2 km box): %d lakes via CollectLakesInBox, %d lake cells in 7x7 tiles (%d tiles with lakes, %d tile-local bodies); max depth %.0f cm, max radius %.0f m; deep lakes >= 6 m: %d (max radius %.0f m)"),
			LakesA.Num(), LakeCells2K, TilesWithLake, LakeBodies2K, MaxLakeDepth2K, MaxLakeRadius * 0.01f, DeepLakeCount, MaxDeepLakeRadius * 0.01f);
		UE_LOG(LogExoWorld, Display, TEXT("Hydrology lakes detail: nearest lake centre (%.0f, %.0f) cm, radius %.0f m, max depth %.0f cm, surface %.0f cm, %.0f m from spawn | nearest deep lake (>= 6 m): centre (%.0f, %.0f) cm, radius %.0f m, max depth %.0f cm, surface %.0f cm, %.0f m from spawn (shoreline ~%.0f m)"),
			NearestLake.CenterCm.X, NearestLake.CenterCm.Y, NearestLake.RadiusCm * 0.01f, NearestLake.MaxDepthCm, NearestLake.SurfaceZcm, NearestLakeDistCm * 0.01f,
			NearestDeepLake.CenterCm.X, NearestDeepLake.CenterCm.Y, NearestDeepLake.RadiusCm * 0.01f, NearestDeepLake.MaxDepthCm, NearestDeepLake.SurfaceZcm, NearestDeepDistCm * 0.01f,
			FMath::Max(0.0f, NearestDeepDistCm - NearestDeepLake.RadiusCm * 1.15f) * 0.01f);
		UE_LOG(LogExoWorld, Display, TEXT("Hydrology lake list: %s"), *([](const TArray<FDebugLakeInfo>& Infos)
		{
			FString S;
			for (int32 k = 0; k < Infos.Num() && k < 12; ++k)
			{
				S += FString::Printf(TEXT("[c(%.0f,%.0f) r%.0f m d%.1f m lvl%.0f] "), Infos[k].CenterCm.X, Infos[k].CenterCm.Y, Infos[k].RadiusCm * 0.01f, Infos[k].MaxDepthCm * 0.01f, Infos[k].SurfaceZcm);
			}
			return S;
		}(LakeInfos)));
		Check(LakeCells2K > 0 && LakesA.Num() > 0 && bLakesDet, FString::Printf(TEXT("Lakes exist within ~2 km of spawn (%d lakes, %d lake cells) and CollectLakesInBox is deterministic"), LakesA.Num(), LakeCells2K));
		Check(LakeInfos.Num() >= 1 && DeepLakeCount >= 1 && MaxLakeDepth2K >= 600.0f && MaxLakeRadius >= 6000.0f,
			FString::Printf(TEXT("Deep/large lakes exist within ~2 km of spawn (max depth %.1f m, max radius %.0f m, %d lakes >= 6 m deep, deepest nearby at (%.0f, %.0f) cm)"),
				MaxLakeDepth2K * 0.01f, MaxLakeRadius * 0.01f, DeepLakeCount, NearestDeepLake.CenterCm.X, NearestDeepLake.CenterCm.Y));

		// Waterfalls within a 9x9 tile block around the spawn tile (768 m radius around the tile, ~1 km around spawn).
		TArray<FDebugWaterfall> Falls;
		DebugCollectWaterfalls(HydroSeed, STX - 4, STX + 4, STY - 4, STY + 4, Falls);
		int32 FallsNear = 0;
		float NearestFallDistCm = 1.0e30f;
		FDebugWaterfall NearestFall;
		for (const FDebugWaterfall& F : Falls)
		{
			const float Dx = F.XCm - static_cast<float>(Spawn.X);
			const float Dy = F.YCm - static_cast<float>(Spawn.Y);
			const float Dist = FMath::Sqrt(Dx * Dx + Dy * Dy);
			if (Dist <= 100000.0f)
			{
				++FallsNear;
			}
			if (Dist < NearestFallDistCm)
			{
				NearestFallDistCm = Dist;
				NearestFall = F;
			}
		}
		UE_LOG(LogExoWorld, Display, TEXT("Hydrology waterfalls (9x9 tiles): %d waterfall cells, %d within 1 km of spawn; nearest at (%.0f, %.0f) cm: top %.0f cm -> bottom %.0f cm (drop %.0f cm), %.0f m from spawn, cell (%d,%d)"),
			Falls.Num(), FallsNear, NearestFall.XCm, NearestFall.YCm, NearestFall.TopZcm, NearestFall.BottomZcm, NearestFall.DropCm, NearestFallDistCm * 0.01f, NearestFall.GX, NearestFall.GY);
		Check(Falls.Num() > 0 && FallsNear > 0 && NearestFall.DropCm >= 100.0f,
			FString::Printf(TEXT("Waterfalls exist near spawn (%d cells in 9x9 tiles, %d within 1 km; nearest (%.0f, %.0f) cm, top %.0f -> bottom %.0f cm, drop %.0f cm)"),
				Falls.Num(), FallsNear, NearestFall.XCm, NearestFall.YCm, NearestFall.TopZcm, NearestFall.BottomZcm, NearestFall.DropCm));
		// Determinism after forced LRU eviction (100 fresh tiles far from spawn) + tile-edge samples.
		for (int32 k = 0; k < 100; ++k)
		{
			FTileStats TS;
			DebugGetTileStats(HydroSeed, STX + 60 + k, STY + 60, TS);
		}
		bool bEvictDet = true;
		for (int32 k = 0; k < DetPoints.Num(); ++k)
		{
			const FExoHydroSample S2 = SampleColumn(HydroSeed, static_cast<float>(DetPoints[k].X), static_cast<float>(DetPoints[k].Y));
			bEvictDet &= SameSample(DetBefore[k], S2);
		}
		Check(bImmediateDet && bEvictDet, FString::Printf(TEXT("Hydrology samples are bit-identical across repeated calls, tile-edge points and cache eviction (%d points)"), DetPoints.Num()));

		// Carving: generate a chunk containing a river and check the carved channel cross-section.
		int32 CarveTried = 0;
		bool bCarveOk = false;
		bool bFieldOk = false;
		bool bChunkDet = false;
		bool bChunkSeam = false;
		FString CarveDesc = TEXT("no river candidate found");
		for (int32 ci = 0; ci < RiverCandCount && CarveTried < 4 && !bCarveOk; ++ci)
		{
			const FIntVector Cell = RiverCandCell[ci];
			const FExoHydroSample S = RiverCandSample[ci];
			const float X = RiverCandX[ci];
			const float Y = RiverCandY[ci];
			const float BedZ = S.BedZcm;
			const float SurfZ = S.SurfaceZcm;
			const int32 CZ0 = FMath::FloorToInt((BedZ - 70.0f) / 3200.0f);
			const int32 CZ1 = FMath::FloorToInt((SurfZ + 40.0f) / 3200.0f);
			if (CZ0 != CZ1)
			{
				continue;
			}
			++CarveTried;
			const FIntVector ChunkCoord(FMath::FloorToInt(static_cast<float>(Cell.X) / 32.0f), FMath::FloorToInt(static_cast<float>(Cell.Y) / 32.0f), CZ0);
			FExoChunkData Chunk;
			Generator.GenerateChunk(ChunkCoord, Chunk);
			const float SdfAir = Chunk.SampleSdfCm(FVector(X, Y, BedZ + 30.0f));
			const float SdfBed = Chunk.SampleSdfCm(FVector(X, Y, BedZ - 45.0f));
			const uint8 BedMat = Chunk.GetMaterialAtWorldCm(FVector(X, Y, BedZ - 45.0f));
			const bool bMatOk = BedMat == static_cast<uint8>(EExoMaterial::Sand) || BedMat == static_cast<uint8>(EExoMaterial::Stone) || BedMat == static_cast<uint8>(EExoMaterial::Soil);
			CarveDesc = FString::Printf(TEXT("cell (%d,%d) %s depth %.0f cm, bed %.0f, surface %.0f: air(+30 cm) %.1f cm, solid(-45 cm) %.1f cm, bed material %d"),
				Cell.X, Cell.Y, S.Type == EExoWaterBody::River ? TEXT("river") : (S.Type == EExoWaterBody::Waterfall ? TEXT("waterfall") : TEXT("stream")),
				S.DepthCm, BedZ, SurfZ, SdfAir, SdfBed, static_cast<int32>(BedMat));
			if (!(SdfAir > 2.0f && SdfBed < -2.0f && bMatOk))
			{
				continue;
			}
			// Carved chunks are deterministic and their shared sample planes stay bit-identical to the east neighbour.
			{
				FExoChunkData ChunkRepeat, ChunkEast;
				Generator.GenerateChunk(ChunkCoord, ChunkRepeat);
				Generator.GenerateChunk(ChunkCoord + FIntVector(1, 0, 0), ChunkEast);
				bChunkDet = Chunk.Sdf == ChunkRepeat.Sdf && Chunk.Material == ChunkRepeat.Material;
				bChunkSeam = true;
				for (int32 k = 0; k < 3 && bChunkSeam; ++k)
				{
					for (int32 y = 0; y < Chunk.Dim() && bChunkSeam; ++y)
					{
						for (int32 z = 0; z < Chunk.Dim(); ++z)
						{
							if (Chunk.GetSdf(Chunk.Cells + k, y, z) != ChunkEast.GetSdf(k, y, z) || Chunk.GetMaterial(Chunk.Cells + k, y, z) != ChunkEast.GetMaterial(k, y, z))
							{
								bChunkSeam = false;
								break;
							}
						}
					}
				}
			}
			// SampleField (single-sample API) must reproduce the chunk sample bit for bit (same carve arithmetic).
			{
				const float Lx = FMath::RoundToFloat(X / 100.0f) * 100.0f;
				const float Ly = FMath::RoundToFloat(Y / 100.0f) * 100.0f;
				const float Lz = FMath::FloorToFloat((BedZ - 45.0f) / 100.0f) * 100.0f;
				const FVector ChunkOrigin = Chunk.GetOriginCm();
				const int32 SIx = FMath::RoundToInt((Lx - static_cast<float>(ChunkOrigin.X)) / 100.0f) + 1;
				const int32 SIy = FMath::RoundToInt((Ly - static_cast<float>(ChunkOrigin.Y)) / 100.0f) + 1;
				const int32 SIz = FMath::RoundToInt((Lz - static_cast<float>(ChunkOrigin.Z)) / 100.0f) + 1;
				float FieldSdfM = 0.0f;
				EExoMaterial FieldMat = EExoMaterial::Air;
				Generator.SampleField(FVector(Lx, Ly, Lz), FieldSdfM, FieldMat);
				bFieldOk = Chunk.InGrid(SIx, SIy, SIz) && Chunk.GetSdf(SIx, SIy, SIz) == ExoSdf::CmToUnits(FieldSdfM * 100.0f)
					&& Chunk.GetMaterial(SIx, SIy, SIz) == static_cast<uint8>(FieldMat);
			}
			// Bank: step perpendicular to the flow outside any footprint; terrain there must be solid above the water surface.
			const float Px = -static_cast<float>(S.FlowDir.Y);
			const float Py = static_cast<float>(S.FlowDir.X);
			for (int32 Side = -1; Side <= 1 && !bCarveOk; Side += 2)
			{
				for (int32 Step = 0; Step < 8 && !bCarveOk; ++Step)
				{
					const float L = 150.0f + 80.0f * static_cast<float>(Step);
					const float BX = X + Px * L * static_cast<float>(Side);
					const float BY = Y + Py * L * static_cast<float>(Side);
					if (BX < Chunk.GetBoundsMinCm().X + 10.0 || BX > Chunk.GetBoundsMaxCm().X - 10.0 || BY < Chunk.GetBoundsMinCm().Y + 10.0 || BY > Chunk.GetBoundsMaxCm().Y - 10.0)
					{
						break;
					}
					if (SampleColumn(HydroSeed, BX, BY).Type != EExoWaterBody::None)
					{
						continue;
					}
					const float SdfBank = Chunk.SampleSdfCm(FVector(BX, BY, SurfZ + 15.0f));
					const uint8 BankMat = Chunk.GetMaterialAtWorldCm(FVector(BX, BY, SurfZ + 15.0f));
					const bool bBankMatOk = BankMat == static_cast<uint8>(EExoMaterial::Soil) || BankMat == static_cast<uint8>(EExoMaterial::Stone);
					if (SdfBank < -1.0f && bBankMatOk)
					{
						bCarveOk = true;
						CarveDesc += FString::Printf(TEXT(", bank at %.0f cm lateral: sdf(+15 cm above surface) %.1f cm, bank material %d (soil/stone, not sand)"), L, SdfBank, static_cast<int32>(BankMat));
					}
				}
			}
		}
		Check(RiverCandCount > 0 && bCarveOk && bFieldOk && bChunkDet && bChunkSeam,
			FString::Printf(TEXT("Carved river channel: air above bed, solid below, bed material sand/stone/soil, banks above water surface, SampleField matches chunk, carved chunk deterministic and seams identical (%s, SampleField %d, det %d, seam %d)"),
				*CarveDesc, bFieldOk ? 1 : 0, bChunkDet ? 1 : 0, bChunkSeam ? 1 : 0));

		// Spawn avoidance: dry meadow, no water / wet bank within 9 m.
		{
			const bool bSpawnDry = SampleColumn(HydroSeed, static_cast<float>(Spawn.X), static_cast<float>(Spawn.Y)).Type == EExoWaterBody::None;
			const float SpawnWet = GetBaselineWetness(HydroSeed, static_cast<float>(Spawn.X), static_cast<float>(Spawn.Y), SpawnHeight + 30.0f);
			int32 RingWater = 0, RingWet = 0;
			for (int32 k = 0; k < 12; ++k)
			{
				const float Ang = static_cast<float>(k) * (6.2831853f / 12.0f);
				const float RX = static_cast<float>(Spawn.X) + FMath::Cos(Ang) * 900.0f;
				const float RY = static_cast<float>(Spawn.Y) + FMath::Sin(Ang) * 900.0f;
				if (SampleColumn(HydroSeed, RX, RY).Type != EExoWaterBody::None)
				{
					++RingWater;
				}
				if (GetBaselineWetness(HydroSeed, RX, RY, SpawnHeight - 80.0f) > 0.05f)
				{
					++RingWet;
				}
			}
			Check(bSpawnDry && RingWater == 0 && RingWet == 0, FString::Printf(TEXT("Spawn point avoids rivers/lakes and wet banks within 9 m (centre wetness %.3f, ring water %d, ring wet %d)"), SpawnWet, RingWater, RingWet));
		}
	}

	// ---------------------------------------------------------------- Stage 3: additive soil fill ops / dams (Agent A8)
	{
		// Profile decoding: 4/5 are additive fills, 3 and unknown values fall back to the safe Sphere dig.
		FExoDigOp ProfileProbe;
		ProfileProbe.Profile = static_cast<uint8>(EExoDigProfile::FillSphere);
		const bool bFillSphereProfile = ProfileProbe.GetProfile() == EExoDigProfile::FillSphere && ProfileProbe.IsFillProfile();
		ProfileProbe.Profile = static_cast<uint8>(EExoDigProfile::FillCapsule);
		const bool bFillCapsuleProfile = ProfileProbe.GetProfile() == EExoDigProfile::FillCapsule && ProfileProbe.IsFillProfile();
		ProfileProbe.Profile = static_cast<uint8>(EExoDigProfile::Directional);
		const bool bDirNotFill = ProfileProbe.GetProfile() == EExoDigProfile::Directional && !ProfileProbe.IsFillProfile();
		ProfileProbe.Profile = 3;
		const bool bGapNotFill = ProfileProbe.GetProfile() == EExoDigProfile::Sphere && !ProfileProbe.IsFillProfile();
		ProfileProbe.Profile = 250;
		const bool bUnknownNotFill = ProfileProbe.GetProfile() == EExoDigProfile::Sphere && !ProfileProbe.IsFillProfile();
		Check(bFillSphereProfile && bFillCapsuleProfile && bDirNotFill && bGapNotFill && bUnknownNotFill,
			TEXT("Fill profiles decode from the raw byte (FillSphere=4, FillCapsule=5); gap/unknown values fall back to Sphere dig"));

		// Client mining requests must never be able to create additive fill ops.
		FExoDigOp ClientFillOp;
		ClientFillOp.Center = FVector(100.0, 0.0, 0.0);
		ClientFillOp.Axis = FVector(0.0, 0.0, -1.0);
		ClientFillOp.RadiusCm = 90.0f;
		ClientFillOp.Profile = static_cast<uint8>(EExoDigProfile::FillSphere);
		FExoDigOp SanitizedOut;
		const bool bMiningRejectsFillSphere = !FExoMiningTools::SanitizeClientDigOp(ClientFillOp, FVector::ZeroVector, 520.0f, 0, SanitizedOut);
		ClientFillOp.Profile = static_cast<uint8>(EExoDigProfile::FillCapsule);
		ClientFillOp.RadiusCm = 80.0f;
		ClientFillOp.LengthCm = 200.0f;
		const bool bMiningRejectsFillCapsule = !FExoMiningTools::SanitizeClientDigOp(ClientFillOp, FVector::ZeroVector, 520.0f, 2, SanitizedOut);
		Check(bMiningRejectsFillSphere && bMiningRejectsFillCapsule, TEXT("Client mining sanitizer rejects FillSphere/FillCapsule profiles (fills are host-authoritative only)"));

		auto MakeUniformChunk = [](int16 SdfUnits, EExoMaterial Mat) -> FExoChunkData
		{
			FExoChunkData D;
			D.Allocate(16, 100.0f);
			D.Coord = FIntVector(0, 0, 0);
			for (int32 I = 0; I < D.Sdf.Num(); ++I)
			{
				D.Sdf[I] = SdfUnits;
				D.Material[I] = static_cast<uint8>(Mat);
			}
			return D;
		};
		const int16 FillAirSdf = ExoSdf::CmToUnits(1000.0f); // +10 m of air
		const int16 FillRockSdf = static_cast<int16>(-ExoSdf::CmToUnits(1000.0f)); // -10 m of solid

		// 1) Synthetic all-air chunk: FillSphere grows solid Soil inside the shape only.
		FExoChunkData FillAir = MakeUniformChunk(FillAirSdf, EExoMaterial::Air);
		const FVector FillCenter = FillAir.GetSampleWorldPosCm(8, 8, 8); // world (700, 700, 700)
		FExoDigOp FillSphereOp;
		FillSphereOp.Center = FillCenter;
		FillSphereOp.Axis = FVector(0.0, 0.0, 1.0);
		FillSphereOp.RadiusCm = 230.0f;
		FillSphereOp.LengthCm = 0.0f;
		FillSphereOp.Profile = static_cast<uint8>(EExoDigProfile::FillSphere);
		FillSphereOp.Seed = 11;
		FillSphereOp.Sequence = 101;

		FVector FillMin, FillMax;
		FExoVoxelOps::GetDigBoundsCm(FillSphereOp, FillMin, FillMax);
		const double FillPad = static_cast<double>(ExoWorldConst::DefaultVoxelSizeCm) + 2.0;
		const bool bFillBoundsOk =
			FMath::IsNearlyEqual(FillMin.X, FillCenter.X - 230.0 - FillPad, 0.01) && FMath::IsNearlyEqual(FillMax.X, FillCenter.X + 230.0 + FillPad, 0.01)
			&& FMath::IsNearlyEqual(FillMin.Y, FillCenter.Y - 230.0 - FillPad, 0.01) && FMath::IsNearlyEqual(FillMax.Y, FillCenter.Y + 230.0 + FillPad, 0.01)
			&& FMath::IsNearlyEqual(FillMin.Z, FillCenter.Z - 230.0 - FillPad, 0.01) && FMath::IsNearlyEqual(FillMax.Z, FillCenter.Z + 230.0 + FillPad, 0.01);
		Check(bFillBoundsOk, TEXT("FillSphere bounds cover the sphere AABB plus one-sample padding"));

		const bool bFillApplied = FExoVoxelOps::ApplyDigOp(FillAir, FillSphereOp);
		const int16 FillCenterSdf = FillAir.GetSdf(8, 8, 8);
		const uint8 FillCenterMat = FillAir.GetMaterial(8, 8, 8);
		const int16 ExpectedFillCenterSdf = static_cast<int16>(-ExoSdf::CmToUnits(230.0f));
		// Lattice neighbour (9,8,9): world (800,700,800), 141.4 cm from the centre (inside r=230).
		const int16 ExpectedInsideSdf = static_cast<int16>(-ExoSdf::CmToUnits(FExoVoxelOps::DigShapeSignedDistanceCm(FillAir.GetSampleWorldPosCm(9, 8, 9), FillSphereOp)));
		const int16 FillInsideSdf = FillAir.GetSdf(9, 8, 9);
		const uint8 FillInsideMat = FillAir.GetMaterial(9, 8, 9);
		// Far sample (14,14,14): world (1300,1300,1300), ~1039 cm from the centre: outside, untouched.
		const int16 FillOutsideSdf = FillAir.GetSdf(14, 14, 14);
		const uint8 FillOutsideMat = FillAir.GetMaterial(14, 14, 14);
		Check(bFillApplied && FillCenterSdf == ExpectedFillCenterSdf && FillCenterMat == static_cast<uint8>(EExoMaterial::Soil),
			FString::Printf(TEXT("FillSphere turns air into solid Soil (centre sdf %d units, expected %d)"), FillCenterSdf, ExpectedFillCenterSdf));
		Check(FillInsideSdf < 0 && FillInsideSdf == ExpectedInsideSdf && FillInsideMat == static_cast<uint8>(EExoMaterial::Soil),
			FString::Printf(TEXT("FillSphere SDF equals -shapeSdf inside the shape (sdf %d units at 141 cm from centre)"), FillInsideSdf));
		Check(FillOutsideSdf == FillAirSdf && FillOutsideMat == static_cast<uint8>(EExoMaterial::Air),
			TEXT("FillSphere leaves samples outside the shape untouched (still air)"));

		const TArray<int16> FillSdfAfterOnce = FillAir.Sdf;
		const TArray<uint8> FillMatAfterOnce = FillAir.Material;
		const bool bFillSecondChanged = FExoVoxelOps::ApplyDigOp(FillAir, FillSphereOp);
		Check(!bFillSecondChanged && FillAir.Sdf == FillSdfAfterOnce && FillAir.Material == FillMatAfterOnce,
			TEXT("Fill op replay is idempotent (second apply changes nothing)"));

		FExoChunkData FillDetA = MakeUniformChunk(FillAirSdf, EExoMaterial::Air);
		FExoChunkData FillDetB = MakeUniformChunk(FillAirSdf, EExoMaterial::Air);
		FExoVoxelOps::ApplyDigOp(FillDetA, FillSphereOp);
		FExoVoxelOps::ApplyDigOp(FillDetB, FillSphereOp);
		Check(FillDetA.Sdf == FillDetB.Sdf && FillDetA.Material == FillDetB.Material && FillDetA.Sdf == FillSdfAfterOnce && FillDetA.Material == FillMatAfterOnce,
			TEXT("Fill op is deterministic across independent chunks"));

		// 2) FillCapsule geometry: 200 cm capsule along +Z, radius 120, centred at sample (8,8,8) (world 700,700,700).
		FExoChunkData FillCap = MakeUniformChunk(FillAirSdf, EExoMaterial::Air);
		FExoDigOp FillCapOp = FillSphereOp;
		FillCapOp.Profile = static_cast<uint8>(EExoDigProfile::FillCapsule);
		FillCapOp.RadiusCm = 120.0f;
		FillCapOp.LengthCm = 200.0f;
		FillCapOp.Axis = FVector(0.0, 0.0, 1.0);
		FVector FillCapMin, FillCapMax;
		FExoVoxelOps::GetDigBoundsCm(FillCapOp, FillCapMin, FillCapMax);
		const bool bCapBoundsOk = FillCapMin.Z <= 700.0 - 100.0 - 120.0 && FillCapMax.Z >= 700.0 + 100.0 + 120.0
			&& FillCapMin.X <= 700.0 - 120.0 && FillCapMax.X >= 700.0 + 120.0;
		const bool bCapChanged = FExoVoxelOps::ApplyDigOp(FillCap, FillCapOp);
		const int16 CapMidSdf = FillCap.GetSdf(8, 8, 8);     // world (700,700,700): full radius 120 -> -307 units
		const int16 CapTopEndSdf = FillCap.GetSdf(8, 8, 9);  // world (700,700,800): on the top axis end -> -307 units
		const int16 CapNearTopSdf = FillCap.GetSdf(8, 8, 10); // world (700,700,900): 100 cm beyond the top end -> -20 cm = -51 units
		const int16 CapOutsideSdf = FillCap.GetSdf(8, 8, 11); // world (700,700,1000): 200 cm beyond the end -> air
		const int16 CapLatInSdf = FillCap.GetSdf(9, 8, 8);    // world (800,700,700): 100 cm lateral -> -51 units
		const int16 CapLatOutSdf = FillCap.GetSdf(10, 8, 8);  // world (900,700,700): 200 cm lateral -> air
		const bool bCapValuesOk = CapMidSdf == static_cast<int16>(-ExoSdf::CmToUnits(120.0f)) && CapTopEndSdf == CapMidSdf
			&& CapNearTopSdf == static_cast<int16>(-ExoSdf::CmToUnits(20.0f)) && CapLatInSdf == CapNearTopSdf;
		const bool bCapMatsOk = FillCap.GetMaterial(8, 8, 8) == static_cast<uint8>(EExoMaterial::Soil)
			&& FillCap.GetMaterial(8, 8, 10) == static_cast<uint8>(EExoMaterial::Soil)
			&& FillCap.GetMaterial(8, 8, 11) == static_cast<uint8>(EExoMaterial::Air)
			&& FillCap.GetMaterial(10, 8, 8) == static_cast<uint8>(EExoMaterial::Air);
		Check(bCapBoundsOk && bCapChanged && bCapValuesOk && bCapMatsOk && CapOutsideSdf == FillAirSdf && CapLatOutSdf == FillAirSdf,
			FString::Printf(TEXT("FillCapsule fills along its axis and rounds the caps (mid %d, end %d, near-top %d, lateral-in %d, outside %d units)"),
				CapMidSdf, CapTopEndSdf, CapNearTopSdf, CapLatInSdf, CapOutsideSdf));

		// 3) Material preservation: air layer (z index >= 9) over solid Stone (z index <= 8).
		FExoChunkData FillPreserve = MakeUniformChunk(FillRockSdf, EExoMaterial::Stone);
		for (int32 X = 0; X < FillPreserve.Dim(); ++X)
		{
			for (int32 Y = 0; Y < FillPreserve.Dim(); ++Y)
			{
				for (int32 Z = 9; Z < FillPreserve.Dim(); ++Z)
				{
					FillPreserve.SetSample(X, Y, Z, FillAirSdf, static_cast<uint8>(EExoMaterial::Air));
				}
			}
		}
		FExoDigOp PreserveOp = FillSphereOp;
		PreserveOp.Center = FVector(700.0, 700.0, 800.0); // sample lattice point (8,8,9), just inside the air layer
		const bool bPreserveChanged = FExoVoxelOps::ApplyDigOp(FillPreserve, PreserveOp);
		// (7,7,9) world (600,600,800): air, 141 cm from the centre -> newly solid Soil.
		// (7,7,7) world (600,600,700): Stone, 173 cm from the centre (inside the fill shape), but its
		// existing solid distance (10 m) is deeper than the fill, so SDF and material stay untouched.
		const int16 NewSolidSdf = FillPreserve.GetSdf(7, 7, 9);
		const uint8 NewSolidMat = FillPreserve.GetMaterial(7, 7, 9);
		const int16 OldStoneSdf = FillPreserve.GetSdf(7, 7, 7);
		const uint8 OldStoneMat = FillPreserve.GetMaterial(7, 7, 7);
		Check(bPreserveChanged && NewSolidSdf < 0 && NewSolidMat == static_cast<uint8>(EExoMaterial::Soil)
			&& OldStoneMat == static_cast<uint8>(EExoMaterial::Stone) && OldStoneSdf == FillRockSdf,
			TEXT("Fill assigns Soil only to newly solidified samples; already-solid Stone keeps its material and SDF"));

		// 4) Generated chunk: fill sphere in the air above the terrain -> solid Soil; replay deterministic.
		FExoChunkData FillBase;
		Generator.GenerateChunk(Coord, FillBase);
		int32 FillAirX = INDEX_NONE, FillAirY = INDEX_NONE, FillAirZ = INDEX_NONE;
		for (int32 Iz = FillBase.Dim() - 3; Iz >= 2 && FillAirZ == INDEX_NONE; --Iz)
		{
			for (int32 Iy = 2; Iy < FillBase.Dim() - 2 && FillAirZ == INDEX_NONE; ++Iy)
			{
				for (int32 Ix = 2; Ix < FillBase.Dim() - 2; ++Ix)
				{
					if (FillBase.GetSdf(Ix, Iy, Iz) > 400 && FillBase.GetMaterial(Ix, Iy, Iz) == static_cast<uint8>(EExoMaterial::Air))
					{
						FillAirX = Ix;
						FillAirY = Iy;
						FillAirZ = Iz;
						break;
					}
				}
			}
		}
		FExoDigOp GenFillOp;
		GenFillOp.Center = FillBase.GetSampleWorldPosCm(FMath::Max(FillAirX, 2), FMath::Max(FillAirY, 2), FMath::Max(FillAirZ, 2));
		GenFillOp.Axis = FVector(0.0, 0.0, 1.0);
		GenFillOp.RadiusCm = 150.0f;
		GenFillOp.LengthCm = 0.0f;
		GenFillOp.Profile = static_cast<uint8>(EExoDigProfile::FillSphere);
		GenFillOp.Seed = 3;
		GenFillOp.Sequence = 7;
		FExoChunkData GenFillDirect = FillBase;
		FExoChunkData GenFillReplay = FillBase;
		const bool bGenFillChanged = FExoVoxelOps::ApplyDigOp(GenFillDirect, GenFillOp);
		const bool bGenFillReplayChanged = FExoVoxelOps::ApplyDigOp(GenFillReplay, GenFillOp);
		const bool bGenFillIdempotent = !FExoVoxelOps::ApplyDigOp(GenFillReplay, GenFillOp);
		const int16 GenFillSdf = FillAirZ != INDEX_NONE ? GenFillDirect.GetSdf(FillAirX, FillAirY, FillAirZ) : 0;
		const uint8 GenFillMat = FillAirZ != INDEX_NONE ? GenFillDirect.GetMaterial(FillAirX, FillAirY, FillAirZ) : 0;
		// Two samples (200 cm) laterally from the centre are outside r=150: unchanged base air.
		const int16 GenOutsideBaseSdf = FillAirZ != INDEX_NONE ? FillBase.GetSdf(FillAirX - 2, FillAirY, FillAirZ) : 0;
		const int16 GenOutsideSdf = FillAirZ != INDEX_NONE ? GenFillDirect.GetSdf(FillAirX - 2, FillAirY, FillAirZ) : 0;
		Check(FillAirZ != INDEX_NONE && bGenFillChanged && bGenFillReplayChanged && bGenFillIdempotent && GenFillSdf < 0
			&& GenFillMat == static_cast<uint8>(EExoMaterial::Soil) && GenOutsideSdf == GenOutsideBaseSdf && GenOutsideSdf > 0
			&& GenFillDirect.Sdf == GenFillReplay.Sdf && GenFillDirect.Material == GenFillReplay.Material,
			FString::Printf(TEXT("Generated chunk: fill sphere in air becomes solid Soil, replay idempotent and deterministic (sdf %d units)"), GenFillSdf));

		// 5) Fill sphere straddling the west/east chunk boundary: both sides fill identically and all
		//    overlapping sample planes (k = 0..2) match in SDF and material.
		FExoChunkData FillEastBase;
		Generator.GenerateChunk(Coord + FIntVector(1, 0, 0), FillEastBase);
		FExoChunkData FillWest = FillBase;
		FExoChunkData FillEastChunk = FillEastBase;
		int32 FillSeamIz = INDEX_NONE;
		for (int32 Iz = FillWest.Dim() - 3; Iz >= 2 && FillSeamIz == INDEX_NONE; --Iz)
		{
			if (FillWest.GetSdf(FillWest.Cells + 1, 17, Iz) > 300 && FillWest.GetMaterial(FillWest.Cells + 1, 17, Iz) == static_cast<uint8>(EExoMaterial::Air))
			{
				FillSeamIz = Iz;
			}
		}
		FExoDigOp SeamFillOp = GenFillOp;
		SeamFillOp.Center = FillWest.GetSampleWorldPosCm(FillWest.Cells + 1, 17, FillSeamIz != INDEX_NONE ? FillSeamIz : 30);
		SeamFillOp.RadiusCm = 130.0f;
		SeamFillOp.Sequence = 8;
		const bool bFillWestChanged = FExoVoxelOps::ApplyDigOp(FillWest, SeamFillOp);
		const bool bFillEastChanged = FExoVoxelOps::ApplyDigOp(FillEastChunk, SeamFillOp);
		bool bFillSeamOk = true;
		for (int32 k = 0; k < 3 && bFillSeamOk; ++k)
		{
			for (int32 y = 0; y < FillWest.Dim() && bFillSeamOk; ++y)
			{
				for (int32 z = 0; z < FillWest.Dim(); ++z)
				{
					if (FillWest.GetSdf(FillWest.Cells + k, y, z) != FillEastChunk.GetSdf(k, y, z)
						|| FillWest.GetMaterial(FillWest.Cells + k, y, z) != FillEastChunk.GetMaterial(k, y, z))
					{
						bFillSeamOk = false;
						break;
					}
				}
			}
		}
		const bool bFillSeamSolid = FillSeamIz != INDEX_NONE
			&& FillWest.GetSdf(FillWest.Cells + 1, 17, FillSeamIz) < 0
			&& FillWest.GetMaterial(FillWest.Cells + 1, 17, FillSeamIz) == static_cast<uint8>(EExoMaterial::Soil)
			&& FillEastChunk.GetSdf(1, 17, FillSeamIz) < 0
			&& FillEastChunk.GetMaterial(1, 17, FillSeamIz) == static_cast<uint8>(EExoMaterial::Soil);
		Check(FillSeamIz != INDEX_NONE && bFillWestChanged && bFillEastChanged && bFillSeamOk && bFillSeamSolid,
			TEXT("Fill across a chunk boundary fills both chunks identically (shared planes match in SDF and material)"));

		// 6) Persistence round-trip: FillSphere + FillCapsule survive the chunk delta file (v3 layout,
		//    Profile byte carries 4/5) and the reloaded ops replay to the identical chunk.
		const FString FillRoot = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SelfTestFill"));
		FExoWorldPersistence FillPersistence;
		FString FillError;
		const bool bFillSlotOpened = FillPersistence.Open(FillRoot, TEXT("SelfTestFill"), 20261227u, 32, 100.0f, true, &FillError);
		FExoDigOp GenFillCapOp;
		GenFillCapOp.Center = GenFillOp.Center;
		GenFillCapOp.Axis = FVector(0.0, 0.0, 1.0);
		GenFillCapOp.RadiusCm = 80.0f;
		GenFillCapOp.LengthCm = 160.0f;
		GenFillCapOp.Profile = static_cast<uint8>(EExoDigProfile::FillCapsule);
		GenFillCapOp.Seed = 5;
		GenFillCapOp.Sequence = 9;
		TArray<FExoDigOp> FillOpsToSave;
		FillOpsToSave.Add(GenFillOp);
		FillOpsToSave.Add(SeamFillOp);
		FillOpsToSave.Add(GenFillCapOp);
		const bool bFillSaved = bFillSlotOpened && FillPersistence.SaveChunkOps(Coord, FillOpsToSave);
		TArray<FExoDigOp> FillLoaded;
		const bool bFillLoaded = bFillSaved && FillPersistence.LoadChunkOps(Coord, FillLoaded);
		const bool bFillRoundTrip = bFillLoaded && FillLoaded.Num() == 3
			&& FillLoaded[0].Profile == static_cast<uint8>(EExoDigProfile::FillSphere) && FillLoaded[0].Sequence == 7
			&& FillLoaded[1].Profile == static_cast<uint8>(EExoDigProfile::FillSphere) && FillLoaded[1].Sequence == 8
			&& FillLoaded[2].Profile == static_cast<uint8>(EExoDigProfile::FillCapsule) && FillLoaded[2].Sequence == 9
			&& FMath::IsNearlyEqual(FillLoaded[2].RadiusCm, 80.0f) && FMath::IsNearlyEqual(FillLoaded[2].LengthCm, 160.0f)
			&& FMath::IsNearlyEqual(static_cast<float>(FillLoaded[1].Center.X), static_cast<float>(SeamFillOp.Center.X), 1.0f);
		Check(bFillRoundTrip, FString::Printf(TEXT("Fill ops reload with Profile/Length/Sequence preserved (chunk v3 layout unchanged; %s)"), *FillError));
		FillPersistence.Close();
		IFileManager::Get().DeleteDirectory(*FillRoot, false, true);

		FExoChunkData FillReplayChunk;
		FExoChunkData FillDirectChunk;
		Generator.GenerateChunk(Coord, FillReplayChunk);
		Generator.GenerateChunk(Coord, FillDirectChunk);
		for (const FExoDigOp& Op : FillLoaded)
		{
			FExoVoxelOps::ApplyDigOp(FillReplayChunk, Op);
		}
		for (const FExoDigOp& Op : FillOpsToSave)
		{
			FExoVoxelOps::ApplyDigOp(FillDirectChunk, Op);
		}
		Check(bFillLoaded && FillReplayChunk.Sdf == FillDirectChunk.Sdf && FillReplayChunk.Material == FillDirectChunk.Material,
			TEXT("Reloaded fill ops replay to the identical chunk as the direct in-memory ops"));
	}

	// ---------------------------------------------------------------- Stage 4: gameplay core (items/inventory/crafting/building) (Agent CORE)
	{
		// --- item registry: 24 required ids, valid definitions, localized names/descriptions, fallbacks
		const TArray<FExoItemDef>& Items = ExoItems::All();
		const TArray<FExoCraftRecipe>& Recipes = ExoItems::Recipes();
		const TCHAR* RequiredItems[] = {
			TEXT("soil"), TEXT("sand"), TEXT("stone"), TEXT("wood_log"), TEXT("plank"), TEXT("stick"), TEXT("plant_fiber"),
			TEXT("iron_ore"), TEXT("copper_ore"), TEXT("gold_ore"), TEXT("silver_ore"), TEXT("uranium_ore"), TEXT("cobalt_ore"),
			TEXT("philonite_ore"), TEXT("iron_ingot"), TEXT("copper_ingot"), TEXT("nail"), TEXT("frame"), TEXT("wood_block_item"),
			TEXT("stone_block_item"), TEXT("tool_axe"), TEXT("tool_pickaxe"), TEXT("tool_mallet"), TEXT("water_skin"),
			// Stage 5 engineering components (Agent CRAFTING)
			TEXT("gold_ingot"), TEXT("silver_ingot"), TEXT("uranium_ingot"), TEXT("cobalt_ingot"), TEXT("philonite_ingot"),
			TEXT("steel_plate"), TEXT("gear"), TEXT("wire"), TEXT("circuit"), TEXT("motor"),
			// Stage 5.1 craftable drills (Agent TOOLS)
			TEXT("tool_borer"), TEXT("tool_widebore"), TEXT("tool_tunnel"), TEXT("tool_directional"),
			// Stage 5.2 regular + rare components (Agent DATA)
			TEXT("metal_pipe"), TEXT("metal_grid"), TEXT("copper_coil"), TEXT("bearing"), TEXT("fasteners"),
			TEXT("servo_drive"), TEXT("energy_cell"), TEXT("composite_plate"), TEXT("philonite_core"), TEXT("gyro_stabilizer"), TEXT("ion_thruster")
		};
		int32 MissingItems = 0;
		for (const TCHAR* Id : RequiredItems)
		{
			if (!ExoItems::Find(FName(Id)))
			{
				++MissingItems;
			}
		}
		int32 BadItemDefs = 0;
		TSet<FName> SeenItemIds;
		for (const FExoItemDef& Def : Items)
		{
			SeenItemIds.Add(Def.Id);
			if (Def.Id.IsNone() || Def.Name.IsEmpty() || Def.Description.IsEmpty() || Def.IconId.IsNone() || Def.MaxStack < 1
				|| !(Def.MassKg > 0.0f) || !FMath::IsFinite(Def.Tint.R) || !FMath::IsFinite(Def.Tint.G) || !FMath::IsFinite(Def.Tint.B)
				|| static_cast<uint8>(Def.Category) > static_cast<uint8>(EExoItemCategory::Misc)
				|| Def.Name == Def.Id.ToString())
			{
				++BadItemDefs;
			}
		}
		Check(Items.Num() == 56 && MissingItems == 0, FString::Printf(TEXT("Stage 4 core: item registry defines 56 items incl. all required ids + Stage 5 components + Stage 5.1 drills + Stage 5.2 components + Stage 5.8 silicon chain (silicon, glass, solar_cell, processor) + flashlight tool (%d items, %d missing)"), Items.Num(), MissingItems));
		Check(BadItemDefs == 0 && SeenItemIds.Num() == Items.Num(), FString::Printf(TEXT("Stage 4 core: item definitions valid (unique ids, localized name != id, description, icon, mass, max stack, tint; %d bad)"), BadItemDefs));
		const FString StoneName = ExoItems::DisplayName(FName(TEXT("stone")));
		const bool bItemLabelsOk = !StoneName.IsEmpty() && !ExoItems::Description(FName(TEXT("stone"))).IsEmpty()
			&& ExoItems::DisplayName(FName(TEXT("no_such_item"))) == TEXT("no_such_item")
			&& ExoItems::Find(FName(TEXT("no_such_item"))) == nullptr
			&& !ExoItems::CategoryLabel(EExoItemCategory::Resource).IsEmpty() && !ExoItems::CategoryLabel(EExoItemCategory::Ore).IsEmpty()
			&& !ExoItems::CategoryLabel(EExoItemCategory::Component).IsEmpty() && !ExoItems::CategoryLabel(EExoItemCategory::Tool).IsEmpty()
			&& !ExoItems::CategoryLabel(EExoItemCategory::Misc).IsEmpty();
		Check(bItemLabelsOk, FString::Printf(TEXT("Stage 4 core: localized item name/description/category labels resolve (%s) and unknown ids fall back to the raw id"), *StoneName));

		// --- recipes: all ingredients/results resolve, yields + categories match the contract
		int32 BadRecipes = 0;
		for (const FExoCraftRecipe& R : Recipes)
		{
			if (!ExoItems::Find(R.ResultItemId) || R.ResultCount < 1 || R.Ingredients.Num() == 0 || R.Category.IsEmpty()
				|| R.Description.IsEmpty() || ExoItems::RecipeCategoryLabel(R).IsEmpty() || ExoItems::FindRecipe(R.Id) != &R)
			{
				++BadRecipes;
			}
			for (const FExoCraftIngredient& Ing : R.Ingredients)
			{
				if (!ExoItems::Find(Ing.ItemId) || Ing.Count < 1)
				{
					++BadRecipes;
				}
			}
		}
		Check(Recipes.Num() >= 9 && BadRecipes == 0 && ExoItems::FindRecipe(FName(TEXT("no_such_recipe"))) == nullptr,
			FString::Printf(TEXT("Stage 4 core: %d recipes resolve (results + ingredients + localized category labels), unknown recipe returns null"), Recipes.Num()));

		struct FExpectedIngredient
		{
			const TCHAR* Item;
			int32 Count;
		};
		auto RecipeYields = [](const TCHAR* RecipeId, const TCHAR* ResultId, int32 ResultCount, std::initializer_list<FExpectedIngredient> Expected) -> bool
		{
			const FExoCraftRecipe* R = ExoItems::FindRecipe(FName(RecipeId));
			if (!R || R->ResultItemId != FName(ResultId) || R->ResultCount != ResultCount || R->Ingredients.Num() != static_cast<int32>(Expected.size()))
			{
				return false;
			}
			for (const FExpectedIngredient& E : Expected)
			{
				bool bFound = false;
				for (const FExoCraftIngredient& Ing : R->Ingredients)
				{
					if (Ing.ItemId == FName(E.Item) && Ing.Count == E.Count)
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
		// Stage 5 crafting contract (Agent CRAFTING): plank x6, tools from wood+stone, ingots only via refiner.
		const bool bRecipeTableOk =
			RecipeYields(TEXT("plank"), TEXT("plank"), 6, { {TEXT("wood_log"), 1} })
			&& RecipeYields(TEXT("stick"), TEXT("stick"), 2, { {TEXT("plank"), 1} })
			&& RecipeYields(TEXT("frame"), TEXT("frame"), 1, { {TEXT("plank"), 2}, {TEXT("stick"), 2} })
			&& RecipeYields(TEXT("wood_block_item"), TEXT("wood_block_item"), 1, { {TEXT("plank"), 6} })
			&& RecipeYields(TEXT("stone_block_item"), TEXT("stone_block_item"), 1, { {TEXT("stone"), 12} })
			&& RecipeYields(TEXT("nail"), TEXT("nail"), 4, { {TEXT("iron_ingot"), 1} })
			&& RecipeYields(TEXT("tool_mallet"), TEXT("tool_mallet"), 1, { {TEXT("stick"), 2}, {TEXT("plank"), 4} })
			&& RecipeYields(TEXT("tool_axe"), TEXT("tool_axe"), 1, { {TEXT("stick"), 2}, {TEXT("stone"), 3} })
			&& RecipeYields(TEXT("tool_pickaxe"), TEXT("tool_pickaxe"), 1, { {TEXT("stick"), 2}, {TEXT("stone"), 4} })
			&& RecipeYields(TEXT("tool_borer"), TEXT("tool_borer"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1} })
			&& RecipeYields(TEXT("tool_widebore"), TEXT("tool_widebore"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1}, {TEXT("circuit"), 1} })
			&& RecipeYields(TEXT("tool_tunnel"), TEXT("tool_tunnel"), 1, { {TEXT("iron_ingot"), 3}, {TEXT("gear"), 2}, {TEXT("circuit"), 1}, {TEXT("motor"), 1}, {TEXT("servo_drive"), 1} })
			&& RecipeYields(TEXT("tool_directional"), TEXT("tool_directional"), 1, { {TEXT("steel_plate"), 2}, {TEXT("gear"), 2}, {TEXT("circuit"), 2}, {TEXT("motor"), 1}, {TEXT("energy_cell"), 1}, {TEXT("composite_plate"), 1}, {TEXT("servo_drive"), 1} })
			&& RecipeYields(TEXT("flashlight"), TEXT("flashlight"), 1, { {TEXT("glass"), 1}, {TEXT("wire"), 2}, {TEXT("energy_cell"), 1} })
			&& Recipes.Num() == 14
			&& ExoItems::FindRecipe(FName(TEXT("iron_ingot"))) == nullptr
			&& ExoItems::FindRecipe(FName(TEXT("copper_ingot"))) == nullptr;
		Check(bRecipeTableOk, TEXT("Stage 4 core / Stage 5 / Stage 5.1 / Stage 5.2 / Stage 5.8: recipe table matches the contract (plank x6, stick x2, frame, wood x6/stone x12 block items, nail x4, mallet, axe 2 stick+3 stone, pickaxe 2 stick+4 stone, pulse borer 2 stick+2 iron ingot+gear, wide bore +circuit, tunnel cutter 3 iron ingot+2 gear+circuit+motor+servo drive, directional drill 2 metal plate+2 gear+2 circuit+motor+energy cell+composite plate+servo drive, flashlight glass+2 wire+energy cell; 14 recipes; ingot smelting removed)"));

		// --- building registry: 6 blocks with resolving costs, sizes and categories
		const TArray<FExoBuildBlockDef>& Blocks = ExoBuilding::Blocks();
		int32 BadBlocks = 0;
		for (const FExoBuildBlockDef& B : Blocks)
		{
			if (B.Id.IsNone() || B.Name.IsEmpty() || B.Description.IsEmpty() || B.IconId.IsNone() || !(B.SizeCm > 0.0f) || B.Cost.Num() == 0
				|| !FMath::IsFinite(B.Tint.R) || !FMath::IsFinite(B.Tint.G) || !FMath::IsFinite(B.Tint.B))
			{
				++BadBlocks;
			}
			for (const FExoCraftIngredient& Cost : B.Cost)
			{
				if (!ExoItems::Find(Cost.ItemId) || Cost.Count < 1)
				{
					++BadBlocks;
				}
			}
		}
		auto BlockDefined = [](const TCHAR* Id, float Size, EExoBuildCategory Category, const TCHAR* CostItem, int32 CostCount) -> bool
		{
			const FExoBuildBlockDef* D = ExoBuilding::Find(FName(Id));
			return D && FMath::IsNearlyEqual(D->SizeCm, Size) && D->Category == Category && D->Cost.Num() == 1
				&& D->Cost[0].ItemId == FName(CostItem) && D->Cost[0].Count == CostCount;
		};
		const bool bBlockTableOk = Blocks.Num() == 6
			&& BlockDefined(TEXT("wood_block"), 100.0f, EExoBuildCategory::Wood, TEXT("plank"), 4)
			&& BlockDefined(TEXT("wood_panel"), 50.0f, EExoBuildCategory::Wood, TEXT("plank"), 2)
			&& BlockDefined(TEXT("stone_block"), 100.0f, EExoBuildCategory::Stone, TEXT("stone"), 4)
			&& BlockDefined(TEXT("stone_brick"), 25.0f, EExoBuildCategory::Stone, TEXT("stone"), 1)
			&& BlockDefined(TEXT("frame_block"), 100.0f, EExoBuildCategory::Frame, TEXT("frame"), 2)
			&& BlockDefined(TEXT("frame_small"), 50.0f, EExoBuildCategory::Frame, TEXT("frame"), 1)
			&& !ExoBuilding::CategoryLabel(EExoBuildCategory::Wood).IsEmpty() && !ExoBuilding::CategoryLabel(EExoBuildCategory::Stone).IsEmpty()
			&& !ExoBuilding::CategoryLabel(EExoBuildCategory::Frame).IsEmpty()
			&& ExoBuilding::DisplayName(FName(TEXT("no_such_block"))) == TEXT("no_such_block");
		Check(BadBlocks == 0 && bBlockTableOk, FString::Printf(TEXT("Stage 4 core: building registry defines the 6 contract blocks with resolving costs, sizes, icons and category labels (%d blocks, %d bad)"), Blocks.Num(), BadBlocks));

		// --- inventory: default state works without BeginPlay/world
		UExoInventoryComponent* Inv = NewObject<UExoInventoryComponent>(GetTransientPackage());
		bool bInvInitOk = Inv && Inv->GetSlotCount() == 48 && Inv->GetSlots().Num() == 48 && Inv->GetSelectedHotbar() == 0 && Inv->FindFirstEmptySlot() == 0;
		for (int32 I = 0; Inv && I < 48; ++I)
		{
			bInvInitOk = bInvInitOk && Inv->GetSlot(I).IsEmpty();
		}
		for (int32 I = 0; Inv && I < 8; ++I)
		{
			bInvInitOk = bInvInitOk && Inv->GetHotbarSlot(I) == INDEX_NONE && Inv->GetHotbarStack(I).IsEmpty();
		}
		Check(bInvInitOk && Inv->CountItem(FName(TEXT("stone"))) == 0 && Inv->GetTotalMassKg() == 0.0f,
			TEXT("Stage 4 core: default-constructed inventory has 48 empty slots, 8 unbound hotbar cells, selected 0 and zero mass (no world/BeginPlay required)"));

		// --- grant: stack merge + overflow + unknown item rejection
		const int32 RemainderStone = Inv->GrantItem(FName(TEXT("stone")), 120);
		const bool bGrantOk = RemainderStone == 0 && Inv->CountItem(FName(TEXT("stone"))) == 120 && Inv->GetSlot(0).ItemId == FName(TEXT("stone"))
			&& Inv->GetSlot(0).Count == 99 && Inv->GetSlot(1).Count == 21 && Inv->GetTotalMassKg() > 0.0f && Inv->FindSlotWithItem(FName(TEXT("stone"))) == 0;
		for (int32 I = 0; I < 46; ++I)
		{
			Inv->GrantItem(FName(TEXT("soil")), 99);
		}
		const int32 Overflow = Inv->GrantItem(FName(TEXT("soil")), 50);
		const int32 UnknownRemainder = Inv->GrantItem(FName(TEXT("no_such_item")), 5);
		Check(bGrantOk && Inv->FindFirstEmptySlot() == INDEX_NONE && Overflow == 50 && Inv->CountItem(FName(TEXT("soil"))) == 46 * 99 && UnknownRemainder == 5 && Inv->CountItem(FName(TEXT("no_such_item"))) == 0,
			TEXT("Stage 4 core: GrantItem merges stacks up to MaxStack, spills to new slots, returns overflow (50) when full and rejects unknown items"));

		// --- consume: atomic across stacks, fails cleanly when short
		UExoInventoryComponent* Inv2 = NewObject<UExoInventoryComponent>(GetTransientPackage());
		Inv2->GrantItem(FName(TEXT("wood_log")), 130); // slot0 = 99, slot1 = 31
		const bool bConsumeOk = Inv2->ConsumeItem(FName(TEXT("wood_log")), 100) && Inv2->CountItem(FName(TEXT("wood_log"))) == 30
			&& Inv2->GetSlot(0).Count == 30 && Inv2->GetSlot(1).IsEmpty();
		const bool bConsumeFail = !Inv2->ConsumeItem(FName(TEXT("wood_log")), 31) && Inv2->CountItem(FName(TEXT("wood_log"))) == 30
			&& !Inv2->ConsumeItem(FName(TEXT("stone")), 1) && Inv2->ConsumeItem(FName(TEXT("wood_log")), 0);
		Check(bConsumeOk && bConsumeFail, TEXT("Stage 4 core: ConsumeItem removes across stacks (100 of 130 leaves 30) and rejects insufficient amounts without changing state"));

		// --- move / swap / split / merge / hotbar bindings
		UExoInventoryComponent* Inv3 = NewObject<UExoInventoryComponent>(GetTransientPackage());
		Inv3->GrantItem(FName(TEXT("plank")), 40); // slot 0
		Inv3->GrantItem(FName(TEXT("stick")), 10); // slot 1
		Inv3->AssignHotbar_Server(0, 0);
		Inv3->MoveSlot_Server(0, 5); // move to an empty slot: hotbar binding follows
		const bool bMoveOk = Inv3->GetSlot(0).IsEmpty() && Inv3->GetSlot(5).ItemId == FName(TEXT("plank")) && Inv3->GetSlot(5).Count == 40 && Inv3->GetHotbarSlot(0) == 5;
		Inv3->MoveSlot_Server(1, 5); // different items -> swap, hotbar binding follows
		const bool bSwapOk = Inv3->GetSlot(5).ItemId == FName(TEXT("stick")) && Inv3->GetSlot(5).Count == 10
			&& Inv3->GetSlot(1).ItemId == FName(TEXT("plank")) && Inv3->GetSlot(1).Count == 40 && Inv3->GetHotbarSlot(0) == 1;
		Inv3->SplitSlot_Server(1, -1); // half of 40 -> first empty slot 0
		const bool bSplitHalfOk = Inv3->GetSlot(1).Count == 20 && Inv3->GetSlot(0).ItemId == FName(TEXT("plank")) && Inv3->GetSlot(0).Count == 20;
		Inv3->MoveSlot_Server(0, 1); // merge identical stacks: 20 + 20 = 40
		const bool bMergeOk = Inv3->GetSlot(1).Count == 40 && Inv3->GetSlot(0).IsEmpty();
		Inv3->MoveSlot_Server(1, 1);
		Inv3->MoveSlot_Server(-1, 3);
		Inv3->MoveSlot_Server(1, 999); // invalid indices are no-ops
		Inv3->SplitSlot_Server(1, 5); // explicit split count: 35 + 5
		const bool bSplitExplicitOk = Inv3->GetSlot(1).Count == 35 && Inv3->GetSlot(0).Count == 5 && Inv3->GetSlot(0).ItemId == FName(TEXT("plank"));
		Inv3->AssignHotbar_Server(1, 1);
		Inv3->AssignHotbar_Server(2, 0);
		Inv3->SwapHotbar_Server(1, 2);
		const bool bHotbarSwapOk = Inv3->GetHotbarSlot(1) == 0 && Inv3->GetHotbarSlot(2) == 1
			&& Inv3->GetHotbarStack(1).ItemId == FName(TEXT("plank")) && Inv3->GetHotbarStack(1).Count == 5;
		Inv3->PreviewSelectHotbar(4);
		const bool bSelectOk = Inv3->GetSelectedHotbar() == 4 && Inv3->GetSelectedHotbarStack().IsEmpty();
		Inv3->AssignHotbar_Server(3, 1); // slot 1 was bound to cell 2 -> cells swap (cell 2 takes old cell 3 = empty)
		const bool bRebindOk = Inv3->GetHotbarSlot(3) == 1 && Inv3->GetHotbarSlot(2) == INDEX_NONE && Inv3->GetHotbarSlot(1) == 0;
		Inv3->AssignHotbar_Server(3, INDEX_NONE);
		Inv3->PreviewSelectHotbar(99); // invalid selection ignored
		Check(bMoveOk && bSwapOk && bSplitHalfOk && bMergeOk && bSplitExplicitOk && bHotbarSwapOk && bSelectOk && bRebindOk
			&& Inv3->GetHotbarSlot(3) == INDEX_NONE && Inv3->GetSelectedHotbar() == 4,
			TEXT("Stage 4 core: MoveSlot (move/swap/merge), SplitSlot (half + explicit), AssignHotbar (bind/rebind swap/clear), SwapHotbar and hotbar selection all behave"));

		// --- drop: without a world the items leave the slot (pickup spawning only happens in a live world)
		UExoInventoryComponent* Inv4 = NewObject<UExoInventoryComponent>(GetTransientPackage());
		Inv4->GrantItem(FName(TEXT("stone")), 10);
		Inv4->DropSlot_Server(0, 4);
		const bool bDropPartial = Inv4->GetSlot(0).Count == 6;
		Inv4->DropSlot_Server(0, -1);
		const bool bDropAll = Inv4->GetSlot(0).IsEmpty() && Inv4->CountItem(FName(TEXT("stone"))) == 0;
		Inv4->DropSlot_Server(0, 1);
		Inv4->DropSlot_Server(99, 1);
		Check(bDropPartial && bDropAll, TEXT("Stage 4 core: DropSlot removes the requested amount or the whole stack and ignores empty/invalid slots"));

		// --- crafting: atomic validation, chains, insufficient resources rejected without partial consumption
		UExoInventoryComponent* Inv5 = NewObject<UExoInventoryComponent>(GetTransientPackage());
		const bool bCraftRejectedEmpty = !Inv5->Craft_Server(TEXT("tool_axe"), 1) && !Inv5->Craft_Server(TEXT("no_such_recipe"), 1)
			&& !Inv5->Craft_Server(TEXT("plank"), 0) && !Inv5->Craft_Server(TEXT("plank"), 100000) && Inv5->FindFirstEmptySlot() == 0;
		Inv5->GrantItem(FName(TEXT("wood_log")), 3);
		const bool bPlankCraft = Inv5->Craft_Server(TEXT("plank"), 2) && Inv5->CountItem(FName(TEXT("wood_log"))) == 1 && Inv5->CountItem(FName(TEXT("plank"))) == 12;
		const bool bStickCraft = Inv5->Craft_Server(TEXT("stick"), 1) && Inv5->CountItem(FName(TEXT("plank"))) == 11 && Inv5->CountItem(FName(TEXT("stick"))) == 2;
		Inv5->GrantItem(FName(TEXT("stone")), 3);
		const bool bAxeCraft = Inv5->Craft_Server(TEXT("tool_axe"), 1) && Inv5->CountItem(FName(TEXT("tool_axe"))) == 1
			&& Inv5->CountItem(FName(TEXT("stick"))) == 0 && Inv5->CountItem(FName(TEXT("stone"))) == 0;
		Inv5->GrantItem(FName(TEXT("iron_ingot")), 1);
		const bool bNailCraft = Inv5->Craft_Server(TEXT("nail"), 1) && Inv5->CountItem(FName(TEXT("nail"))) == 4 && Inv5->CountItem(FName(TEXT("iron_ingot"))) == 0;
		const bool bCraftRejectedShort = !Inv5->Craft_Server(TEXT("tool_pickaxe"), 1) && Inv5->CountItem(FName(TEXT("tool_pickaxe"))) == 0
			&& Inv5->CountItem(FName(TEXT("stick"))) == 0 && Inv5->CountItem(FName(TEXT("plank"))) == 11 && Inv5->CountItem(FName(TEXT("nail"))) == 4;
		const FExoCraftRecipe* FrameRecipe = ExoItems::FindRecipe(FName(TEXT("frame")));
		const FExoCraftRecipe* StickRecipe = ExoItems::FindRecipe(FName(TEXT("stick")));
		const bool bCanCraftFlags = FrameRecipe && StickRecipe && !Inv5->CanCraft(*FrameRecipe, 1) && Inv5->CanCraft(*StickRecipe, 1) && !Inv5->CanCraft(*StickRecipe, 12);
		Check(bCraftRejectedEmpty && bPlankCraft && bStickCraft && bAxeCraft && bNailCraft && bCraftRejectedShort && bCanCraftFlags,
			TEXT("Stage 4 core: CraftServer crafts chains atomically (3 logs -> 12 planks -> axe 2 stick+3 stone -> nails), rejects unknown/zero/overflow counts and leaves state untouched when short"));

		// --- JSON export/import round-trip (slots + hotbar + selection) and corrupt input handling
		UExoInventoryComponent* Dst = NewObject<UExoInventoryComponent>(GetTransientPackage());
		const FString Json5 = Inv5->ExportStateJson();
		const bool bImportCounts = Dst->ImportStateJson(Json5) && Dst->CountItem(FName(TEXT("tool_axe"))) == 1
			&& Dst->CountItem(FName(TEXT("plank"))) == 11 && Dst->CountItem(FName(TEXT("nail"))) == 4
			&& Dst->CountItem(FName(TEXT("stick"))) == 0 && Dst->CountItem(FName(TEXT("wood_log"))) == 1;
		bool bSlotsEqual = true;
		for (int32 I = 0; I < 48; ++I)
		{
			bSlotsEqual = bSlotsEqual && Dst->GetSlot(I).ItemId == Inv5->GetSlot(I).ItemId && Dst->GetSlot(I).Count == Inv5->GetSlot(I).Count;
		}
		const bool bHotbarRoundTrip = Dst->ImportStateJson(Inv3->ExportStateJson())
			&& Dst->GetSelectedHotbar() == Inv3->GetSelectedHotbar()
			&& Dst->GetHotbarStack(1).ItemId == Inv3->GetHotbarStack(1).ItemId && Dst->GetHotbarStack(1).Count == Inv3->GetHotbarStack(1).Count
			&& Dst->GetHotbarStack(2).Count == Inv3->GetHotbarStack(2).Count
			&& Dst->GetHotbarSlot(3) == Inv3->GetHotbarSlot(3) && Dst->GetHotbarSlot(5) == Inv3->GetHotbarSlot(5);
		const bool bReimportStable = Dst->ImportStateJson(Dst->ExportStateJson()) && Dst->CountItem(FName(TEXT("plank"))) == 40;
		const bool bImportRejectsGarbage = !Dst->ImportStateJson(TEXT("not json")) && !Dst->ImportStateJson(TEXT("{}")) && !Dst->ImportStateJson(FString())
			&& Dst->CountItem(FName(TEXT("plank"))) == 40;
		Check(bImportCounts && bSlotsEqual && bHotbarRoundTrip && bReimportStable && bImportRejectsGarbage,
			TEXT("Stage 4 core: inventory JSON export/import round-trips slots, hotbar and selection; corrupt payloads are rejected without changing state"));

		// --- profile: sanitised display name, accent clamp, drink cooldown, health clamp 0..100 (Stage 5.2: death at 0)
		UExoProfileComponent* Prof = NewObject<UExoProfileComponent>(GetTransientPackage());
		const bool bProfDefaults = Prof && FMath::IsNearlyEqual(Prof->Health, 100.0f) && FMath::IsNearlyEqual(Prof->Water, 100.0f)
			&& FMath::IsNearlyEqual(Prof->Energy, 100.0f) && Prof->GetHealth01() == 1.0f && !Prof->GetEffectiveName().IsEmpty();
		Prof->RequestSetProfile(FString(TEXT("  ")) + FString::Chr(1) + FString(TEXT("  Alice   Wonderland   The Third  ")), 99);
		const FString CleanName = Prof->DisplayName;
		const bool bNameSanitized = CleanName == TEXT("Alice Wonderland The") && CleanName.Len() == 20 && Prof->AccentIndex == 5 && Prof->GetEffectiveName() == CleanName;
		Prof->RequestSetProfile(FString(TEXT("   ")) + FString::Chr(7), 2);
		const bool bNameFallback = !Prof->DisplayName.IsEmpty() && Prof->DisplayName != TEXT("   ") && Prof->AccentIndex == 2 && !Prof->GetEffectiveName().IsEmpty();
		Prof->Water = 50.0f;
		const bool bDrinkOk = Prof->Server_Drink() && FMath::IsNearlyEqual(Prof->Water, 80.0f);
		const bool bDrinkCoolingDown = !Prof->Server_Drink() && FMath::IsNearlyEqual(Prof->Water, 80.0f);
		Prof->Server_TakeDamage(30.0f, TEXT("self-test"));
		const bool bDamageOk = FMath::IsNearlyEqual(Prof->Health, 70.0f);
		Prof->Server_TakeDamage(500.0f, TEXT("self-test"));
		const bool bHealthFloor = FMath::IsNearlyEqual(Prof->Health, 0.0f) && FMath::IsNearlyEqual(Prof->GetHealth01(), 0.0f);
		Check(bProfDefaults && bNameSanitized && bNameFallback && bDrinkOk && bDrinkCoolingDown && bDamageOk && bHealthFloor,
			TEXT("Stage 4 core: profile sanitises names (trim/control chars/20-char cap/fallback), clamps accent, enforces drink cooldown and 30-water restore, clamps health to 0..100 (death at 0, Stage 5.2)"));

		// --- voxel hook: ApplyDigOp reports removed solid samples per material (out-param + thread-local capture)
		FExoChunkData VoxBase;
		Generator.GenerateChunk(Coord, VoxBase);
		const FVector VoxOrigin = VoxBase.GetOriginCm();
		double DigZ = VoxOrigin.Z + 1600.0;
		for (int32 Try = 0; Try < 40; ++Try)
		{
			const FVector Probe(VoxOrigin.X + 1600.0, VoxOrigin.Y + 1600.0, VoxOrigin.Z + 1500.0 + Try * 50.0);
			if (VoxBase.SampleSdfCm(Probe) < -100.0f)
			{
				DigZ = Probe.Z;
				break;
			}
		}
		FExoDigOp VoxDig;
		VoxDig.Center = FVector(VoxOrigin.X + 1600.0, VoxOrigin.Y + 1600.0, DigZ);
		VoxDig.Axis = FVector(0.0, 0.0, -1.0);
		VoxDig.RadiusCm = 220.0f;
		VoxDig.Profile = static_cast<uint8>(EExoDigProfile::Sphere);

		FExoChunkData VoxAfter = VoxBase;
		int32 RemovedByMat[16];
		FMemory::Memset(RemovedByMat, 0xAB, sizeof(RemovedByMat));
		const bool bVoxChanged = FExoVoxelOps::ApplyDigOp(VoxAfter, VoxDig, RemovedByMat);
		int32 ExpectedByMat[16] = {};
		int32 ExpectedTotal = 0;
		for (int32 I = 0; I < VoxBase.Sdf.Num(); ++I)
		{
			if (VoxBase.Sdf[I] < 0 && VoxAfter.Sdf[I] >= 0)
			{
				++ExpectedTotal;
				const uint8 Mat = VoxBase.Material[I];
				if (Mat < 16)
				{
					++ExpectedByMat[Mat];
				}
			}
		}
		int32 ReportedTotal = 0;
		int32 DistinctMaterials = 0;
		bool bRemovedCountsMatch = true;
		for (int32 M = 0; M < 16; ++M)
		{
			ReportedTotal += RemovedByMat[M];
			DistinctMaterials += ExpectedByMat[M] > 0 ? 1 : 0;
			bRemovedCountsMatch = bRemovedCountsMatch && RemovedByMat[M] == ExpectedByMat[M];
		}
		Check(bVoxChanged && ExpectedTotal > 0 && ReportedTotal == ExpectedTotal && bRemovedCountsMatch,
			FString::Printf(TEXT("Stage 4 core: ApplyDigOp reports removed solid samples per material (%d samples across %d material(s))"), ReportedTotal, DistinctMaterials));

		FExoChunkData VoxCaptured = VoxBase;
		FExoVoxelOps::BeginRemovedCountCapture();
		FExoVoxelOps::ApplyDigOp(VoxCaptured, VoxDig);
		int32 CaptureCounts[16] = {};
		FExoVoxelOps::EndRemovedCountCapture(CaptureCounts);
		FExoChunkData VoxAfterCapture = VoxBase;
		const bool bNullOutParamOk = FExoVoxelOps::ApplyDigOp(VoxAfterCapture, VoxDig, nullptr) && VoxAfterCapture.Sdf == VoxAfter.Sdf && VoxAfterCapture.Material == VoxAfter.Material;
		bool bCaptureMatches = true;
		for (int32 M = 0; M < 16; ++M)
		{
			bCaptureMatches = bCaptureMatches && CaptureCounts[M] == RemovedByMat[M];
		}
		Check(bNullOutParamOk && bCaptureMatches,
			TEXT("Stage 4 core: thread-local removed-count capture matches the out-param counts for the world manager, and the out-param is optional"));
	}


	// ---------------------------------------------------------------- Stage 4: Black Alder trees (Agent ALDER)
	{
		const uint32 TreeSeed = 20261227u;

		// ---- 1) registry: 20 pack variants (9 forest + 5 field + 6 sapling), valid tables
		bool bRegistryOk = (FExoTreeRegistry::Num() == 20) && !FExoTreeRegistry::GetSpeciesDisplayName().IsEmpty();
		int32 CountForest = 0, CountField = 0, CountSapling = 0;
		for (int32 V = 0; V < FExoTreeRegistry::Num(); ++V)
		{
			const uint8 Variant = static_cast<uint8>(V);
			const FExoTreeVariantDef& Def = FExoTreeRegistry::Get(Variant);
			CountForest += Def.Category == EExoTreeCategory::Forest ? 1 : 0;
			CountField += Def.Category == EExoTreeCategory::Field ? 1 : 0;
			CountSapling += Def.Category == EExoTreeCategory::Sapling ? 1 : 0;
			const bool bOne = Def.Index == Variant && Def.Key.Len() > 3 && Def.MeshPath.Contains(TEXT("/Game/BlackAlder/Geometry/SimpleWind/SM_BlackAlder_"))
				&& Def.MeshPath.EndsWith(Def.AssetName + TEXT(".") + TEXT("SM_BlackAlder_") + Def.AssetName)
				&& Def.MeshHeightCm > 50.0f && Def.MeshCrownRadiusCm > 20.0f
				&& Def.ScaleMax > Def.ScaleMin && Def.ScaleMin >= 0.5f && Def.ScaleMax <= 1.6f
				&& Def.BaseHealth >= 20.0f && Def.BaseHealth <= 200.0f
				&& Def.WoodMin >= 1 && Def.WoodMax >= Def.WoodMin && Def.WoodMax <= 6
				&& FExoTreeRegistry::TrunkRadiusAtZ(Variant, 1.0f, 80.0f) > 1.0f
				&& FExoTreeRegistry::FindByAssetName(Def.AssetName) == V;
			bRegistryOk &= bOne;
		}
		Check(bRegistryOk && CountForest == 9 && CountField == 5 && CountSapling == 6,
			FString::Printf(TEXT("Stage 4 trees: registry defines the 20 Black Alder variants from the pack (forest %d, field %d, sapling %d) with valid paths/scales/HP/wood tables"), CountForest, CountField, CountSapling));

		// ---- 2) HP & wood yield tables
		bool bHpYieldOk = true;
		uint64 YieldHash = 0x1234567ULL;
		for (int32 V = 0; V < FExoTreeRegistry::Num(); ++V)
		{
			const uint8 Variant = static_cast<uint8>(V);
			const FExoTreeVariantDef& Def = FExoTreeRegistry::Get(Variant);
			const float HpMin = FExoTreeRegistry::ComputeMaxHealth(Variant, Def.ScaleMin);
			const float HpMax = FExoTreeRegistry::ComputeMaxHealth(Variant, Def.ScaleMax);
			bHpYieldOk &= HpMin >= 20.0f && HpMax <= 200.0f && HpMax >= HpMin;
			for (int32 i = 0; i < 64; ++i)
			{
				YieldHash = ExoTreeIds::Mix64(YieldHash + static_cast<uint64>(i));
				const int32 Y = FExoTreeRegistry::ComputeWoodYield(YieldHash, Variant, Def.ScaleMax);
				bHpYieldOk &= (Y >= Def.WoodMin && Y <= Def.WoodMax);
				if (Def.IsSapling())
				{
					bHpYieldOk &= (Y >= 1 && Y <= 2 && HpMax <= 60.0f);
				}
				else
				{
					bHpYieldOk &= (Y >= 4 && Y <= 6 && HpMax >= 50.0f);
				}
			}
		}
		const FExoItemDef* WoodLog = ExoItems::Find(FName(TEXT("wood_log")));
		Check(bHpYieldOk && WoodLog != nullptr,
			TEXT("Stage 4 trees: HP per variant scales with size (25..165, saplings <= 60), deterministic wood_log yield is 4-6 for mature trees and 1-2 for saplings, wood_log item resolves"));

		// ---- 2b) F-harvest table on felled trunks
		bool bLogsTableOk = true;
		int32 BigCount = 0, SmallMatureCount = 0, SaplingCount = 0;
		for (int32 V = 0; V < FExoTreeRegistry::Num(); ++V)
		{
			const FExoTreeVariantDef& Def = FExoTreeRegistry::Get(static_cast<uint8>(V));
			const int32 L = FExoTreeRegistry::ComputeHarvestLogs(static_cast<uint8>(V), Def.ScaleMax);
			if (Def.IsSapling())
			{
				bLogsTableOk &= (L >= 1 && L <= 2);
				++SaplingCount;
			}
			else
			{
				bLogsTableOk &= (L == 3 || L == 4);
				BigCount += L == 4 ? 1 : 0;
				SmallMatureCount += L == 3 ? 1 : 0;
			}
		}
		Check(bLogsTableOk && BigCount >= 5 && SmallMatureCount >= 3 && SaplingCount == 6
			&& FExoTreeRegistry::ComputeHarvestLogs(FExoTreeRegistry::FindByAssetName(TEXT("Sapling_06")), 1.0f) == 2
			&& FExoTreeRegistry::ComputeHarvestLogs(FExoTreeRegistry::FindByAssetName(TEXT("Forest_01")), 1.0f) == 4,
			FString::Printf(TEXT("Stage 4 trees: felled trunks yield 3-4 F-harvest logs (big %d / small mature %d), Sapling_06 yields 2 and small saplings 1 (%d sapling variants)"), BigCount, SmallMatureCount, SaplingCount));

		// ---- 3) deterministic placement: same seed -> identical list, different seed -> different
		FExoTreeGenParams GenParams;
		GenParams.Seed = TreeSeed;
		const FVector TreeSpawn = Generator.FindSpawnPointCm();
		GenParams.SpawnClearPos = TreeSpawn;
		const FIntPoint TreeSpawnChunk = FExoTreeGenerator::WorldToChunkXY(TreeSpawn);

		TArray<FExoTreeGenEntry> RepA, RepB, RepOther;
		FExoTreeGenerator::GenerateChunk(Generator, GenParams, FIntPoint(3, -2), RepA);
		FExoTreeGenerator::GenerateChunk(Generator, GenParams, FIntPoint(3, -2), RepB);
		FExoTreeGenParams OtherSeedParams = GenParams;
		OtherSeedParams.Seed = TreeSeed + 17u;
		FExoTreeGenerator::GenerateChunk(Generator, OtherSeedParams, FIntPoint(3, -2), RepOther);
		bool bSame = RepA.Num() == RepB.Num() && RepA.Num() > 0;
		for (int32 i = 0; bSame && i < RepA.Num(); ++i)
		{
			bSame &= RepA[i].Id == RepB[i].Id && RepA[i].Variant == RepB[i].Variant && RepA[i].Pos.Equals(RepB[i].Pos, 0.001) && RepA[i].Yaw == RepB[i].Yaw && RepA[i].Scale == RepB[i].Scale;
		}
		bool bSeedDiffers = (RepA.Num() != RepOther.Num());
		int32 OverlapIds = 0;
		for (const FExoTreeGenEntry& A : RepA)
		{
			for (const FExoTreeGenEntry& B : RepOther)
			{
				OverlapIds += (A.Id == B.Id) ? 1 : 0;
			}
		}
		bSeedDiffers |= (OverlapIds == 0);
		Check(bSame && bSeedDiffers, FString::Printf(TEXT("Stage 4 trees: generator is deterministic for (seed, chunk) (%d trees identical) and a different seed yields a different forest (%d shared ids)"), RepA.Num(), OverlapIds));

		// ---- 4) placement rules over a 7x7 chunk region around the spawn
		int32 NumGen = 0, NumForest = 0, NumField = 0, NumSapling = 0, NumInWater = 0, NumFloating = 0, NumOutside = 0, NumTooClose = 0, NumSpawnBlocked = 0;
		int32 MaxPerChunk = 0, ChunksWithTrees = 0;
		TSet<uint64> SeenIds;
		bool bSpacingOk = true;
		TSet<int32> VariantSeen;
		for (int32 Cy = TreeSpawnChunk.Y - 3; Cy <= TreeSpawnChunk.Y + 3; ++Cy)
		{
			for (int32 Cx = TreeSpawnChunk.X - 3; Cx <= TreeSpawnChunk.X + 3; ++Cx)
			{
				TArray<FExoTreeGenEntry> Entries;
				FExoTreeGenerator::GenerateChunk(Generator, GenParams, FIntPoint(Cx, Cy), Entries);
				MaxPerChunk = FMath::Max(MaxPerChunk, Entries.Num());
				ChunksWithTrees += Entries.Num() > 0 ? 1 : 0;
				const double MinX = static_cast<double>(Cx) * FExoTreeGenerator::ChunkSizeCm;
				const double MinY = static_cast<double>(Cy) * FExoTreeGenerator::ChunkSizeCm;
				for (int32 i = 0; i < Entries.Num(); ++i)
				{
					const FExoTreeGenEntry& E = Entries[i];
					++NumGen;
					SeenIds.Add(E.Id);
					VariantSeen.Add(E.Variant);
					const FExoTreeVariantDef& Def = FExoTreeRegistry::Get(E.Variant);
					if (Def.Category == EExoTreeCategory::Forest) { ++NumForest; }
					else if (Def.Category == EExoTreeCategory::Field) { ++NumField; }
					else { ++NumSapling; }

					if (E.Pos.X < MinX || E.Pos.X >= MinX + FExoTreeGenerator::ChunkSizeCm || E.Pos.Y < MinY || E.Pos.Y >= MinY + FExoTreeGenerator::ChunkSizeCm)
					{
						++NumOutside;
					}
					// Never in water or on the carved bank: the candidate and a 300 cm ring must be dry.
					if (ExoHydrology::SampleColumn(TreeSeed, static_cast<float>(E.Pos.X), static_cast<float>(E.Pos.Y)).Type != EExoWaterBody::None
						|| FExoTreeGenerator::HasWaterInRing(TreeSeed, static_cast<float>(E.Pos.X), static_cast<float>(E.Pos.Y), 300.0f))
					{
						++NumInWater;
					}
					// Grounded on the natural terrain surface (embedded 3 cm).
					const float GroundZ = Generator.GetHeightCm(static_cast<float>(E.Pos.X), static_cast<float>(E.Pos.Y));
					if (FMath::Abs((static_cast<float>(E.Pos.Z) + 3.0f) - GroundZ) > 0.5f)
					{
						++NumFloating;
					}
					// Spawn clearing.
					if (E.Id != 0 && FVector::Dist2D(E.Pos, TreeSpawn) < (Def.IsSapling() ? 165.0f : FExoTreeGenerator::SpawnClearRadiusCm - 1.0f))
					{
						++NumSpawnBlocked;
					}
					// Spacing within the chunk.
					for (int32 j = i + 1; j < Entries.Num(); ++j)
					{
						if (FVector::Dist2D(Entries[i].Pos, Entries[j].Pos) < FExoTreeGenerator::MinSpacingCm - 0.01f || Entries[i].Id == Entries[j].Id)
						{
							bSpacingOk = false;
						}
					}
					for (int32 j = i + 1; j < Entries.Num(); ++j)
					{
						if (FVector::Dist2D(Entries[i].Pos, Entries[j].Pos) < 200.0f)
						{
							++NumTooClose;
						}
					}
				}
			}
		}
		Check(NumGen > 30 && NumGen == SeenIds.Num() && NumGen <= 49 * 25 && NumOutside == 0 && bSpacingOk && NumTooClose == 0,
			FString::Printf(TEXT("Stage 4 trees: 49-chunk survey generated %d unique trees inside chunk bounds (max %d/chunk, %d chunks populated), pairwise spacing >= %.0f cm respected"), NumGen, MaxPerChunk, ChunksWithTrees, FExoTreeGenerator::MinSpacingCm));
		Check(NumInWater == 0 && NumFloating == 0 && NumSpawnBlocked == 0,
			FString::Printf(TEXT("Stage 4 trees: no tree in water or on a carved bank (%d), all sit on the terrain surface (%d floating), spawn clearing respected (%d too close)"), NumInWater, NumFloating, NumSpawnBlocked));
		Check(NumForest > 0 && NumField > 0 && NumSapling > 0 && VariantSeen.Num() >= 12,
			FString::Printf(TEXT("Stage 4 trees: biome rules place alder groves and hill forest (forest %d, field %d, sapling %d, %d distinct variants in the survey)"), NumForest, NumField, NumSapling, VariantSeen.Num()));

		// ---- 5) axe trace math: exact trunk hit, miss, aim assist
		const FVector TrunkBase(1000.0, 2000.0, 300.0);
		const FVector RayOrigin = TrunkBase + FVector(-380.0, 0.0, 120.0);
		ExoTreeMath::FTrunkHit TrunkHit;
		const bool bExactHit = ExoTreeMath::RayVsTrunk(RayOrigin, FVector(1, 0, 0), TrunkBase, 30.0f, 20.0f, 170.0f, 400.0f, TrunkHit)
			&& FMath::Abs(TrunkHit.T - 350.0f) < 0.5f && FMath::Abs(TrunkHit.Point.X - (TrunkBase.X - 30.0)) < 0.5f;
		const bool bMissFar = !ExoTreeMath::RayVsTrunk(RayOrigin, FVector(1, 0, 0), TrunkBase, 30.0f, 20.0f, 170.0f, 300.0f, TrunkHit); // out of reach
		const bool bMissHigh = !ExoTreeMath::RayVsTrunk(RayOrigin + FVector(0, 0, 200.0), FVector(1, 0, 0), TrunkBase, 30.0f, 20.0f, 170.0f, 600.0f, TrunkHit);
		const bool bMissSide = !ExoTreeMath::RayVsTrunk(RayOrigin, FVector(0, 1, 0), TrunkBase, 30.0f, 20.0f, 170.0f, 300.0f, TrunkHit);
		// Aim assist: ray parallel to +X passing 70 cm beside the trunk axis (within 120 cm assist, outside the 30 cm trunk).
		float AssistT = 0.0f;
		ExoTreeMath::FTrunkHit AssistHit;
		const bool bAssistHit = ExoTreeMath::AimAssistTrunk(RayOrigin + FVector(0, 70.0, 0), FVector(1, 0, 0), TrunkBase, 30.0f, 20.0f, 170.0f, 300.0f, 120.0f, AssistT, AssistHit);
		const bool bAssistPointOnTrunk = bAssistHit && FMath::Abs(FVector::Dist2D(AssistHit.Point, TrunkBase) - 30.0f) < 0.5f && AssistHit.Normal.X < -0.9f && AssistHit.Normal.Y > 0.1f;
		float NoAssistT = 0.0f;
		ExoTreeMath::FTrunkHit NoAssistHit;
		const bool bAssistReject = !ExoTreeMath::AimAssistTrunk(RayOrigin + FVector(0, 160.0, 0), FVector(1, 0, 0), TrunkBase, 30.0f, 20.0f, 170.0f, 300.0f, 120.0f, NoAssistT, NoAssistHit);
		const bool bAssistTooFar = !ExoTreeMath::AimAssistTrunk(RayOrigin + FVector(0, 70.0, 0), FVector(1, 0, 0), TrunkBase, 30.0f, 20.0f, 170.0f, 250.0f, 120.0f, NoAssistT, NoAssistHit);
		Check(bExactHit && bMissFar && bMissHigh && bMissSide && bAssistHit && bAssistPointOnTrunk && bAssistReject && bAssistTooFar,
			TEXT("Stage 4 trees: axe trace hit/miss geometry (exact cylinder hit at t=350 cm, reach/height/side misses) and aim assist (70 cm offset snaps to the near trunk surface, 160 cm offset and out-of-reach rays rejected)"));

		// ---- 6) terrain-aware rest pose and fall interpolation
		const FVector RestBase(500.0, -300.0, 120.0);
		const float RestYaw = 35.0f;
		const float RestHeight = 1200.0f;
		const float RestRadius = 28.0f;
		auto FlatGround = [](float /*Along*/) { return 120.0f; };
		auto UpHillGround = [](float Along) { return 120.0f + 0.22f * Along; };
		auto DownHillGround = [](float Along) { return 120.0f - 0.10f * Along; };
		FVector FlatLoc, UpLoc, DownLoc;
		FRotator FlatRot, UpRot, DownRot;
		ExoTreeMath::ComputeRestPose(RestBase, RestYaw, RestHeight, RestRadius, FlatGround, FlatLoc, FlatRot);
		ExoTreeMath::ComputeRestPose(RestBase, RestYaw, RestHeight, RestRadius, UpHillGround, UpLoc, UpRot);
		ExoTreeMath::ComputeRestPose(RestBase, RestYaw, RestHeight, RestRadius, DownHillGround, DownLoc, DownRot);
		const float FlatTheta = ExoTreeMath::ThetaFromRestRotation(FlatRot);
		const float UpTheta = ExoTreeMath::ThetaFromRestRotation(UpRot);
		const float DownTheta = ExoTreeMath::ThetaFromRestRotation(DownRot);
		// Rest pose: the fall direction is preserved (vertical plane through FallYaw) and flat ground lies at ~90 deg.
		const FVector FlatAxis = FlatRot.RotateVector(FVector::UpVector);
		const FVector ExpectedDir = FRotator(0.0f, RestYaw, 0.0f).Vector();
		const bool bFlatOk = FMath::Abs(FlatTheta - 90.0f) < 3.0f && FVector::DotProduct(FVector(FlatAxis.X, FlatAxis.Y, 0.0).GetSafeNormal(), ExpectedDir) > 0.999f;
		// Uphill ground tilts the trunk up (theta < 90), downhill lets it point down (theta > 90).
		const bool bSlopesOk = UpTheta < 86.0f && DownTheta > 92.0f && FMath::Abs(UpTheta - FlatTheta) > 2.0f;
		// Fall pose at U=1 equals the rest pose exactly; U=0 is upright at the base.
		FVector Pose0Loc, Pose1Loc;
		FRotator Pose0Rot, Pose1Rot;
		ExoTreeMath::ComputeFallPose(RestBase, RestYaw, RestRadius, UpTheta, 0.0f, 2.15f, Pose0Loc, Pose0Rot);
		ExoTreeMath::ComputeFallPose(RestBase, RestYaw, RestRadius, UpTheta, 1.0f, 2.15f, Pose1Loc, Pose1Rot);
		const bool bPoseEndpoints = Pose0Loc.Equals(RestBase, 0.01) && FMath::Abs(Pose0Rot.Pitch) + FMath::Abs(Pose0Rot.Yaw) + FMath::Abs(Pose0Rot.Roll) < 0.05f
			&& Pose1Loc.Equals(UpLoc, 0.05) && Pose1Rot.Equals(UpRot, 0.05);
		const float FallDurShort = ExoTreeMath::FallDurationSeconds(200.0f);
		const float FallDurTall = ExoTreeMath::FallDurationSeconds(2100.0f);
		Check(bFlatOk && bSlopesOk && bPoseEndpoints && FallDurShort >= 1.5f && FallDurTall <= 2.8f && FallDurTall > FallDurShort,
			FString::Printf(TEXT("Stage 4 trees: terrain-aware rest pose (flat %.1f deg, uphill %.1f deg, downhill %.1f deg), fall pose U=1 matches rest exactly and duration scales with height (%.2f..%.2f s)"), FlatTheta, UpTheta, DownTheta, FallDurShort, FallDurTall));

		// ---- 7) persistence record encode/decode roundtrip + file IO
		TArray<FExoTreeMod> SaveMods;
		{
			FExoTreeMod A;
			A.TreeId = 0x1122334455667788ULL; A.Variant = 3; A.State = EExoTreeState::Damaged; A.Health = 62.5f; A.MaxHealth = 105.0f; A.Stage = 2;
			A.HitZ = 104.25f; A.HitYaw = -137.5f; A.FallYaw = 0.0f; A.BasePos = FVector(1234.5, -987.25, 456.75); A.Yaw = 211.0f; A.Scale = 1.037f;
			SaveMods.Add(A);
			FExoTreeMod B;
			B.TreeId = 0xDEADBEEFCAFEBABEULL; B.Variant = 11; B.State = EExoTreeState::Felled; B.Health = 0.0f; B.MaxHealth = 122.0f; B.Stage = 4;
			B.HitZ = 61.5f; B.HitYaw = 42.0f; B.FallYaw = 222.0f; B.BasePos = FVector(-40.0, 80.0, 56.0); B.Yaw = 17.0f; B.Scale = 0.91f;
			B.bHasRest = true; B.RestLoc = FVector(-41.5, 79.25, 62.5); B.RestRot = FRotator(-1.75f, 222.0f, 0.25f);
			B.LogsTotal = 4; B.LogsRemaining = 1; B.bPileLooted = false;
			SaveMods.Add(B);
			FExoTreeMod C;
			C.TreeId = 0xF00DCAFE00000001ULL; C.Variant = 16; C.State = EExoTreeState::Harvested; C.Health = 0.0f; C.MaxHealth = 35.0f; C.Stage = 4;
			C.FallYaw = 15.0f; C.BasePos = FVector(10.0, 20.0, 30.0); C.Yaw = 5.0f; C.Scale = 1.0f;
			C.bHasRest = true; C.RestLoc = FVector(11.0, 21.0, 32.0); C.RestRot = FRotator(0.0f, 15.0f, 0.0f);
			C.LogsTotal = 2; C.LogsRemaining = 0; C.bPileLooted = true;
			SaveMods.Add(C);
		}
		const FString TreeSaveText = ExoTreePersistence::Serialize(TreeSeed, SaveMods);
		TArray<FExoTreeMod> LoadedMods;
		const bool bParseOk = ExoTreePersistence::Parse(TreeSaveText, TreeSeed, LoadedMods) && LoadedMods.Num() == 3;
		bool bRoundTrip = bParseOk;
		if (bParseOk)
		{
			bRoundTrip &= LoadedMods[0].TreeId == SaveMods[0].TreeId && LoadedMods[0].State == SaveMods[0].State && FMath::Abs(LoadedMods[0].Health - SaveMods[0].Health) < 0.01f
				&& FMath::Abs(LoadedMods[0].HitZ - SaveMods[0].HitZ) < 0.01f && FMath::Abs(LoadedMods[0].BasePos.X - SaveMods[0].BasePos.X) < 0.01f && !LoadedMods[0].bHasRest;
			bRoundTrip &= LoadedMods[1].TreeId == SaveMods[1].TreeId && LoadedMods[1].State == EExoTreeState::Felled && LoadedMods[1].bHasRest
				&& FMath::Abs(LoadedMods[1].RestLoc.Z - SaveMods[1].RestLoc.Z) < 0.01f && FMath::Abs(LoadedMods[1].RestRot.Yaw - SaveMods[1].RestRot.Yaw) < 0.01f
				&& FMath::Abs(LoadedMods[1].FallYaw - SaveMods[1].FallYaw) < 0.01f && FMath::Abs(LoadedMods[1].Scale - SaveMods[1].Scale) < 0.001f;
			bRoundTrip &= LoadedMods[1].LogsTotal == 4 && LoadedMods[1].LogsRemaining == 1 && !LoadedMods[1].bPileLooted;
			bRoundTrip &= LoadedMods[2].TreeId == SaveMods[2].TreeId && LoadedMods[2].State == EExoTreeState::Harvested && LoadedMods[2].LogsRemaining == 0
				&& LoadedMods[2].LogsTotal == 2 && LoadedMods[2].bPileLooted && LoadedMods[2].bHasRest;
		}
		TArray<FExoTreeMod> DummyMods;
		const bool bWrongSeedRejected = !ExoTreePersistence::Parse(TreeSaveText, TreeSeed + 1u, DummyMods);
		const bool bGarbageRejected = !ExoTreePersistence::Parse(TEXT("not a tree journal\nR zzz\n"), TreeSeed, DummyMods);
		const FString TreeTestPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Selftest/trees_selftest.exot"));
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(TreeTestPath), true);
		const bool bFileSave = ExoTreePersistence::SaveToFile(TreeTestPath, TreeSeed, SaveMods);
		TArray<FExoTreeMod> FileMods;
		const bool bFileLoad = bFileSave && ExoTreePersistence::LoadFromFile(TreeTestPath, TreeSeed, FileMods) && FileMods.Num() == 3 && FileMods[1].TreeId == SaveMods[1].TreeId && FileMods[2].State == EExoTreeState::Harvested;
		IFileManager::Get().Delete(*TreeTestPath, false, true, true);
		Check(bRoundTrip && bWrongSeedRejected && bGarbageRejected && bFileLoad,
			TEXT("Stage 4 trees: trees.exot journal round-trips (Damaged + Felled with rest pose + harvest counts, Harvested/looted record; floats within 0.01), rejects foreign seeds/garbage and saves/loads through the file API"));
	}

	// ---------------------------------------------------------------- Stage 5: engineering (Agent MP)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5: engineering construction / power / industry ---"));
		auto RunAgentSuite = [](const TCHAR* Suite, void (*Fn)(TArray<FString>&, TArray<FString>&))
		{
			TArray<FString> SuitePass;
			TArray<FString> SuiteFail;
			Fn(SuitePass, SuiteFail);
			for (const FString& Line : SuitePass)
			{
				Check(true, FString::Printf(TEXT("Stage 5 %s: %s"), Suite, *Line));
			}
			for (const FString& Line : SuiteFail)
			{
				Check(false, FString::Printf(TEXT("Stage 5 %s: %s"), Suite, *Line));
			}
			Check(SuitePass.Num() + SuiteFail.Num() > 0, FString::Printf(TEXT("Stage 5 %s: selftest suite reported results (%d passed, %d failed)"), Suite, SuitePass.Num(), SuiteFail.Num()));
			UE_LOG(LogExoWorld, Display, TEXT("Stage 5 %s selftests: %d passed, %d failed"), Suite, SuitePass.Num(), SuiteFail.Num());
		};
		RunAgentSuite(TEXT("blocks"), &ExoBlocks::SelfTests);
		RunAgentSuite(TEXT("blockmerge"), &ExoBlockMerge::SelfTests);
		RunAgentSuite(TEXT("grid"), &ExoGrid::SelfTests);
		RunAgentSuite(TEXT("structures"), &ExoStructureOps::SelfTests); // Stage 5.8 STRUCT-CONNECT
		RunAgentSuite(TEXT("power"), &ExoPower::SelfTests);
		RunAgentSuite(TEXT("industry"), &ExoIndustrySim::SelfTests);
		RunAgentSuite(TEXT("itemnet"), &ExoItemNetwork::SelfTests);
		RunAgentSuite(TEXT("crafting"), &ExoItems::Stage5SelfTests);
		RunAgentSuite(TEXT("lights"), &ExoLights::SelfTests);          // Stage 5.8 lamp / spotlight blocks + power + pool
		RunAgentSuite(TEXT("flashlight"), &ExoFlash::SelfTests);       // Stage 5.8 handheld flashlight tool

		// ---- persistence: ExportStructureJson / ImportStructureJson round-trip on a synthetic 7-block structure
		ExoBlocks::EnsureInit();
		const FExoBlockDef* RefinerDef = ExoBlocks::Find(FName(TEXT("refiner")));
		const FExoBlockDef* AssemblerDef = ExoBlocks::Find(FName(TEXT("assembler")));
		const FExoBlockDef* SolarDef = ExoBlocks::Find(FName(TEXT("solar_panel")));
		const FExoBlockDef* BatteryDef = ExoBlocks::Find(FName(TEXT("battery_large")));
		const FExoBlockDef* ContainerDef = ExoBlocks::Find(FName(TEXT("container")));
		const FExoBlockDef* ConveyorDef = ExoBlocks::Find(FName(TEXT("conveyor")));
		const FExoBlockDef* WallDef = ExoBlocks::Find(FName(TEXT("wood_wall")));
		const bool bConDefsOk = RefinerDef && AssemblerDef && SolarDef && BatteryDef && ContainerDef && ConveyorDef && WallDef;
		Check(bConDefsOk, TEXT("Stage 5 persistence: block definitions resolve for the JSON round-trip fixture (refiner, assembler, solar_panel, battery_large, container, conveyor, wood_wall)"));

		FString FixtureJson;
		if (bConDefsOk)
		{
			FExoStructure Orig;
			Orig.Id = 7;
			Orig.OwnerPlayerId = 3;
			Orig.AccessMode = 2;
			Orig.OriginCm = FVector(1234.5, -987.25, 456.75);
			Orig.Rotation = FRotator(0.0f, 37.5f, 0.0f).Quaternion();
			Orig.GridKind = 0;
			Orig.Version = 42;
			Orig.TotalGenW = 420.5f;
			Orig.TotalUseW = 85.0f;
			Orig.TotalChargeW = 100.5f;
			Orig.TotalDischargeW = 0.0f;
			Orig.StoredWh = 1500.25f;
			Orig.CapacityWh = 2250.0f;
			Orig.BalanceW = 235.0f;

			// #0 refiner (2x1x1 cells): working, iron_ore 7 + copper_ore 3 in, iron_ingot 2 out.
			FExoBlockInstance Ref;
			Ref.Index = 0;
			Ref.DefId = FName(TEXT("refiner"));
			Ref.Cell = FIntVector(0, 0, 0);
			Ref.Progress = 100;
			Ref.bEnabled = true;
			Ref.ProgressSeconds = 2.5f;
			Ref.ProgressTotal = 4.0f;
			Ref.MachineState = EExoMachineState::Working;
			Ref.CurrentRecipe = FName(TEXT("iron_ingot"));
			Ref.bRequestPower = true;
			Ref.bPowered = true;
			Ref.InPowerW = 25.0f;
			Ref.PowerComponent = 0;
			Ref.InputItems.SetNum(RefinerDef->InputSlots);
			if (Ref.InputItems.IsValidIndex(0)) { Ref.InputItems[0].ItemId = FName(TEXT("iron_ore")); Ref.InputItems[0].Count = 7; }
			if (Ref.InputItems.IsValidIndex(2)) { Ref.InputItems[2].ItemId = FName(TEXT("copper_ore")); Ref.InputItems[2].Count = 3; }
			Ref.OutputItems.SetNum(RefinerDef->OutputSlots);
			if (Ref.OutputItems.IsValidIndex(0)) { Ref.OutputItems[0].ItemId = FName(TEXT("iron_ingot")); Ref.OutputItems[0].Count = 2; }
			Orig.Blocks.Add(Ref);

			// #1 assembler (2x1x1 cells): queue gear x3 + wire x1, iron_ingot 5 in slot 1.
			FExoBlockInstance Asm;
			Asm.Index = 1;
			Asm.DefId = FName(TEXT("assembler"));
			Asm.Cell = FIntVector(2, 0, 0);
			Asm.Progress = 100;
			Asm.bEnabled = true;
			Asm.MachineState = EExoMachineState::Working;
			Asm.InputItems.SetNum(AssemblerDef->InputSlots);
			if (Asm.InputItems.IsValidIndex(1)) { Asm.InputItems[1].ItemId = FName(TEXT("iron_ingot")); Asm.InputItems[1].Count = 5; }
			Asm.OutputItems.SetNum(AssemblerDef->OutputSlots);
			FExoQueueItem Q1;
			Q1.RecipeId = FName(TEXT("gear"));
			Q1.Count = 3;
			FExoQueueItem Q2;
			Q2.RecipeId = FName(TEXT("wire"));
			Q2.Count = 1;
			Asm.Queue.Add(Q1);
			Asm.Queue.Add(Q2);
			Orig.Blocks.Add(Asm);

			// #2 solar panel: rotated 90 deg, disabled, generating 350 W.
			FExoBlockInstance Sol;
			Sol.Index = 2;
			Sol.DefId = FName(TEXT("solar_panel"));
			Sol.Cell = FIntVector(0, 1, 0);
			Sol.LocalRot = FRotator(0.0f, 90.0f, 0.0f).Quaternion();
			Sol.Progress = 100;
			Sol.bEnabled = false;
			Sol.OutPowerW = 350.0f;
			Sol.PowerComponent = 0;
			Orig.Blocks.Add(Sol);

			// #3 large battery: DischargeOnly, 1234.5 Wh stored.
			FExoBlockInstance Bat;
			Bat.Index = 3;
			Bat.DefId = FName(TEXT("battery_large"));
			Bat.Cell = FIntVector(2, 1, 0);
			Bat.Progress = 100;
			Bat.bEnabled = true;
			Bat.BatteryMode = EExoBatteryMode::DischargeOnly;
			Bat.ChargeWh = 1234.5f;
			Bat.DischargeW = 40.0f;
			Bat.InputItems.SetNum(BatteryDef->InputSlots);
			Bat.OutputItems.SetNum(BatteryDef->OutputSlots);
			Bat.PowerComponent = 0;
			Orig.Blocks.Add(Bat);

			// #4 container: Ores filter, gold_ore 4 in slot 5.
			FExoBlockInstance Cont;
			Cont.Index = 4;
			Cont.DefId = FName(TEXT("container"));
			Cont.Cell = FIntVector(4, 1, 0);
			Cont.Progress = 100;
			Cont.bEnabled = true;
			Cont.Filter = EExoItemFilter::Ores;
			Cont.InputItems.SetNum(ContainerDef->InputSlots);
			if (Cont.InputItems.IsValidIndex(5)) { Cont.InputItems[5].ItemId = FName(TEXT("gold_ore")); Cont.InputItems[5].Count = 4; }
			Cont.OutputItems.SetNum(ContainerDef->OutputSlots);
			Orig.Blocks.Add(Cont);

			// #5 conveyor frame (55 %) and #6 wood wall frame (25 %, disabled).
			FExoBlockInstance Conv;
			Conv.Index = 5;
			Conv.DefId = FName(TEXT("conveyor"));
			Conv.Cell = FIntVector(4, 0, 0);
			Conv.Progress = 55;
			Conv.bEnabled = true;
			Orig.Blocks.Add(Conv);

			FExoBlockInstance Wall;
			Wall.Index = 6;
			Wall.DefId = FName(TEXT("wood_wall"));
			Wall.Cell = FIntVector(5, 0, 0);
			Wall.Progress = 25;
			Wall.bEnabled = false;
			Orig.Blocks.Add(Wall);

			FixtureJson = ExoConPersist::ExportStructureJson(Orig);
			FExoStructure ImportedCon;
			const bool bImportOk = ExoConPersist::ImportStructureJson(FixtureJson, ImportedCon);
			Check(bImportOk, FString::Printf(TEXT("Stage 5 persistence: ExportStructureJson -> ImportStructureJson succeeds (%d chars)"), FixtureJson.Len()));
			if (bImportOk)
			{
				const FExoStructure& LoadedCon = ImportedCon;
				const bool bMetaOk = LoadedCon.Id == 7 && LoadedCon.OwnerPlayerId == 3 && LoadedCon.AccessMode == 2 && LoadedCon.GridKind == 0
					&& LoadedCon.OriginCm.Equals(Orig.OriginCm, 0.01) && LoadedCon.Rotation.Equals(Orig.Rotation, 0.001)
					&& FMath::IsNearlyEqual(LoadedCon.TotalGenW, 420.5f, 0.01f) && FMath::IsNearlyEqual(LoadedCon.TotalUseW, 85.0f, 0.01f)
					&& FMath::IsNearlyEqual(LoadedCon.TotalChargeW, 100.5f, 0.01f) && FMath::IsNearlyEqual(LoadedCon.StoredWh, 1500.25f, 0.01f)
					&& FMath::IsNearlyEqual(LoadedCon.CapacityWh, 2250.0f, 0.01f) && FMath::IsNearlyEqual(LoadedCon.BalanceW, 235.0f, 0.01f)
					&& LoadedCon.Version == 42 && LoadedCon.Blocks.Num() == 7;
				Check(bMetaOk, TEXT("Stage 5 persistence: structure metadata round-trips (id, owner, access, origin, quaternion rotation, grid kind, power snapshot, version, block count)"));

				bool bBlocksOk = LoadedCon.Blocks.Num() == 7;
				if (bBlocksOk)
				{
					for (int32 I = 0; I < LoadedCon.Blocks.Num(); ++I)
					{
						bBlocksOk &= LoadedCon.Blocks[I].Index == I && LoadedCon.Blocks[I].DefId == Orig.Blocks[I].DefId && LoadedCon.Blocks[I].Cell == Orig.Blocks[I].Cell
							&& LoadedCon.Blocks[I].Progress == Orig.Blocks[I].Progress && LoadedCon.Blocks[I].bEnabled == Orig.Blocks[I].bEnabled;
					}
					const FExoBlockInstance& LRef = LoadedCon.Blocks[0];
					const FExoBlockInstance& LAsm = LoadedCon.Blocks[1];
					const FExoBlockInstance& LSol = LoadedCon.Blocks[2];
					const FExoBlockInstance& LBat = LoadedCon.Blocks[3];
					const FExoBlockInstance& LCont = LoadedCon.Blocks[4];
					const FExoBlockInstance& LConv = LoadedCon.Blocks[5];
					bBlocksOk &= LRef.MachineState == EExoMachineState::Working && LRef.CurrentRecipe == FName(TEXT("iron_ingot"))
						&& FMath::IsNearlyEqual(LRef.ProgressSeconds, 2.5f, 0.001f) && FMath::IsNearlyEqual(LRef.ProgressTotal, 4.0f, 0.001f)
						&& LRef.bRequestPower && LRef.bPowered && FMath::IsNearlyEqual(LRef.InPowerW, 25.0f, 0.001f) && LRef.PowerComponent == 0;
					bBlocksOk &= LAsm.Queue.Num() == 2 && LAsm.Queue[0].RecipeId == FName(TEXT("gear")) && LAsm.Queue[0].Count == 3
						&& LAsm.Queue[1].RecipeId == FName(TEXT("wire")) && LAsm.Queue[1].Count == 1;
					bBlocksOk &= LSol.LocalRot.Equals(Orig.Blocks[2].LocalRot, 0.001f) && !LSol.bEnabled && FMath::IsNearlyEqual(LSol.OutPowerW, 350.0f, 0.001f);
					bBlocksOk &= LBat.BatteryMode == EExoBatteryMode::DischargeOnly && FMath::IsNearlyEqual(LBat.ChargeWh, 1234.5f, 0.01f) && FMath::IsNearlyEqual(LBat.DischargeW, 40.0f, 0.001f);
					bBlocksOk &= LCont.Filter == EExoItemFilter::Ores && LConv.Progress == 55 && LoadedCon.Blocks[6].Progress == 25 && !LoadedCon.Blocks[6].bEnabled;
				}
				Check(bBlocksOk, TEXT("Stage 5 persistence: block fields round-trip (def, cell, localRot, progress, enabled, battery mode/charge, machine state/recipe/progress/power, container filter, queue entries)"));

				const bool bInvOk = LoadedCon.Blocks.Num() == 7
					&& LoadedCon.Blocks[0].InputItems.Num() == FMath::Max(0, RefinerDef->InputSlots) && LoadedCon.Blocks[0].OutputItems.Num() == FMath::Max(0, RefinerDef->OutputSlots)
					&& LoadedCon.Blocks[0].InputItems[0].ItemId == FName(TEXT("iron_ore")) && LoadedCon.Blocks[0].InputItems[0].Count == 7
					&& LoadedCon.Blocks[0].InputItems[1].IsEmpty() && LoadedCon.Blocks[0].InputItems[2].ItemId == FName(TEXT("copper_ore")) && LoadedCon.Blocks[0].InputItems[2].Count == 3
					&& LoadedCon.Blocks[0].OutputItems[0].ItemId == FName(TEXT("iron_ingot")) && LoadedCon.Blocks[0].OutputItems[0].Count == 2
					&& LoadedCon.Blocks[1].InputItems.Num() == FMath::Max(0, AssemblerDef->InputSlots) && LoadedCon.Blocks[1].InputItems[1].ItemId == FName(TEXT("iron_ingot")) && LoadedCon.Blocks[1].InputItems[1].Count == 5
					&& LoadedCon.Blocks[1].OutputItems.Num() == FMath::Max(0, AssemblerDef->OutputSlots)
					&& LoadedCon.Blocks[3].InputItems.Num() == 0 && LoadedCon.Blocks[3].OutputItems.Num() == 0
					&& LoadedCon.Blocks[4].InputItems.Num() == FMath::Max(0, ContainerDef->InputSlots) && LoadedCon.Blocks[4].InputItems[5].ItemId == FName(TEXT("gold_ore")) && LoadedCon.Blocks[4].InputItems[5].Count == 4
					&& LoadedCon.Blocks[4].OutputItems.Num() == FMath::Max(0, ContainerDef->OutputSlots);
				Check(bInvOk, TEXT("Stage 5 persistence: inventories keep slot indices and are resized to the definition slot counts (refiner 6/4, assembler 8/4, container 27/0, battery 0/0)"));

				// Occupancy rebuilt from the block footprints: 2+2+2+1+1+1+1 = 10 cells.
				const bool bCellsOk = LoadedCon.CellToBlock.Num() == 10
					&& LoadedCon.CellToBlock.Contains(FIntVector(0, 0, 0)) && LoadedCon.CellToBlock.FindRef(FIntVector(0, 0, 0)) == 0
					&& LoadedCon.CellToBlock.FindRef(FIntVector(1, 0, 0)) == 0
					&& LoadedCon.CellToBlock.FindRef(FIntVector(3, 0, 0)) == 1
					&& LoadedCon.CellToBlock.FindRef(FIntVector(1, 1, 0)) == 2
					&& LoadedCon.CellToBlock.FindRef(FIntVector(2, 1, 0)) == 3
					&& LoadedCon.CellToBlock.FindRef(FIntVector(4, 1, 0)) == 4
					&& LoadedCon.CellToBlock.FindRef(FIntVector(4, 0, 0)) == 5
					&& LoadedCon.CellToBlock.FindRef(FIntVector(5, 0, 0)) == 6;
				Check(bCellsOk, TEXT("Stage 5 persistence: CellToBlock occupancy is rebuilt from block footprints (10 cells for 7 blocks incl. 2x1x1 machines)"));
				const FString Json2 = ExoConPersist::ExportStructureJson(LoadedCon);
			if (Json2 != FixtureJson)
			{
				int32 DiffAt = 0;
				const int32 MinLen = FMath::Min(Json2.Len(), FixtureJson.Len());
				while (DiffAt < MinLen && Json2[DiffAt] == FixtureJson[DiffAt])
				{
					++DiffAt;
				}
				UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist round-trip mismatch at %d: orig='%s' vs reexport='%s'"),
					DiffAt, *FixtureJson.Mid(FMath::Max(0, DiffAt - 40), 100), *Json2.Mid(FMath::Max(0, DiffAt - 40), 100));
			}
			Check(Json2 == FixtureJson, TEXT("Stage 5 persistence: export -> import -> export produces identical JSON (stable round-trip)"));

				// Unknown block definitions are skipped without failing the import.
				const FString UnknownDefJson = FixtureJson.Replace(TEXT("\"def\":\"conveyor\""), TEXT("\"def\":\"conveyor_does_not_exist\""));
				FExoStructure Skipped;
				const bool bSkipUnknown = UnknownDefJson != FixtureJson && ExoConPersist::ImportStructureJson(UnknownDefJson, Skipped)
					&& Skipped.Blocks.Num() == 6 && Skipped.CellToBlock.Num() == 9 && !Skipped.CellToBlock.Contains(FIntVector(4, 0, 0));
				bool bSkipClean = Skipped.Blocks.Num() == 6;
				for (const FExoBlockInstance& B : Skipped.Blocks)
				{
					bSkipClean &= B.DefId != FName(TEXT("conveyor_does_not_exist"));
				}
				Check(bSkipUnknown && bSkipClean, TEXT("Stage 5 persistence: block with an unknown def id is skipped on import (remaining 6 blocks, 9 cells, indices recompacted)"));

				// Corrupt / invalid payloads are rejected without touching the output structure.
				FExoStructure Untouched;
				Untouched.Id = 99;
				Untouched.Blocks.Add(Ref);
				const bool bRejectGarbage = !ExoConPersist::ImportStructureJson(TEXT("not json at all"), Untouched) && Untouched.Id == 99 && Untouched.Blocks.Num() == 1;
				const bool bRejectTruncated = !ExoConPersist::ImportStructureJson(FixtureJson.Left(FixtureJson.Len() / 2), Untouched);
				const bool bRejectEmptyObj = !ExoConPersist::ImportStructureJson(TEXT("{}"), Untouched);
				const bool bRejectNoBlocks = !ExoConPersist::ImportStructureJson(TEXT("{\"id\":5}"), Untouched);
				const bool bRejectZeroId = !ExoConPersist::ImportStructureJson(TEXT("{\"id\":0,\"blocks\":[]}"), Untouched);
				Check(bRejectGarbage && bRejectTruncated && bRejectEmptyObj && bRejectNoBlocks && bRejectZeroId && Untouched.Id == 99 && Untouched.Blocks.Num() == 1,
					TEXT("Stage 5 persistence: corrupt/truncated/invalid structure JSON is rejected and leaves the output untouched"));
			}
		}

		// ---- persistence: save file API (Save / ParseFile / Load / ExportJson) with a transient subsystem (no UWorld)
		if (bConDefsOk && !FixtureJson.IsEmpty())
		{
			UExoConstructionSubsystem* TestSub = NewObject<UExoConstructionSubsystem>(GetTransientPackage());
			Check(TestSub != nullptr, TEXT("Stage 5 persistence: transient construction subsystem allocated for the file API test (no UWorld required)"));
			if (TestSub)
			{
				TestSub->AddToRoot();
				const FString SlotSrc = TEXT("ST5ConSrc");
				const FString SlotDst = TEXT("ST5ConDst");
				const FString SlotMixed = TEXT("ST5ConMixed");
				const FString SlotMissing = TEXT("ST5ConMissingSlot");
				const FString DirSrc = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), SlotSrc);
				const FString DirDst = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), SlotDst);
				const FString DirMixed = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), SlotMixed);
				IFileManager::Get().MakeDirectory(*DirSrc, true);
				IFileManager::Get().MakeDirectory(*DirMixed, true);

				const FString Snapshot = FString::Printf(TEXT("{\"version\":1,\"nextId\":8,\"structures\":[%s]}"), *FixtureJson);
				const bool bWroteSrc = FFileHelper::SaveStringToFile(Snapshot, *FPaths::Combine(DirSrc, TEXT("structures.exost")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

				TArray<TSharedPtr<FExoStructure>> Parsed;
				const bool bParse = ExoConPersist::ParseFile(SlotSrc, Parsed) && Parsed.Num() == 1 && Parsed[0].IsValid() && Parsed[0]->Id == 7 && Parsed[0]->Blocks.Num() == 7;
				const bool bLoad = ExoConPersist::Load(*TestSub, SlotSrc) && TestSub->GetStructures().Num() == 1 && TestSub->FindStructure(7).IsValid() && TestSub->FindStructure(7)->Blocks.Num() == 7;
				const FString Exported = ExoConPersist::ExportJson(*TestSub);
				const bool bExportShape = Exported.Contains(TEXT("\"version\":1")) && Exported.Contains(TEXT("\"nextId\":8")) && Exported.Contains(TEXT("\"structures\":["));
				const bool bSave = ExoConPersist::Save(*TestSub, SlotDst);
				const bool bDstExists = FPaths::FileExists(FPaths::Combine(DirDst, TEXT("structures.exost"))) && !FPaths::FileExists(FPaths::Combine(DirDst, TEXT("structures.exost.tmp")));
				TArray<TSharedPtr<FExoStructure>> Reloaded;
				const bool bReload = ExoConPersist::ParseFile(SlotDst, Reloaded) && Reloaded.Num() == 1 && Reloaded[0].IsValid()
					&& ExoConPersist::ExportStructureJson(*Reloaded[0]) == FixtureJson;
				Check(bWroteSrc && bParse && bLoad && bExportShape && bSave && bDstExists && bReload,
					TEXT("Stage 5 persistence: structures.exost save/parse/load round-trip (ParseFile -> Load installs structure #7 -> ExportJson version/nextId -> Save atomic tmp+move -> ParseFile identical structure JSON)"));

				// Missing slot -> false, empty output.
				TArray<TSharedPtr<FExoStructure>> None;
				const bool bMissing = !ExoConPersist::ParseFile(SlotMissing, None) && None.Num() == 0;
				// Corrupt file -> false.
				const FString BadPath = FPaths::Combine(DirMixed, TEXT("structures.exost"));
				FString MixedJson = TEXT("{ this is not valid json");
				FFileHelper::SaveStringToFile(MixedJson, *BadPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
				const bool bCorruptRejected = !ExoConPersist::ParseFile(SlotMixed, None) && None.Num() == 0;
				// Mix of corrupt entries and one valid structure: valid one survives, garbage skipped.
				MixedJson = FString::Printf(TEXT("{\"version\":1,\"structures\":[{\"id\":0,\"blocks\":[]}, null, 17, %s]}"), *FixtureJson);
				const bool bWroteMixed = FFileHelper::SaveStringToFile(MixedJson, *BadPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
				TArray<TSharedPtr<FExoStructure>> MixedOut;
				const bool bMixed = bWroteMixed && ExoConPersist::ParseFile(SlotMixed, MixedOut) && MixedOut.Num() == 1 && MixedOut[0].IsValid() && MixedOut[0]->Id == 7;
				// Duplicate ids are rejected (second copy skipped).
				const FString DupJson = FString::Printf(TEXT("{\"version\":1,\"structures\":[%s,%s]}"), *FixtureJson, *FixtureJson);
				FFileHelper::SaveStringToFile(DupJson, *BadPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
				TArray<TSharedPtr<FExoStructure>> DupOut;
				const bool bDup = ExoConPersist::ParseFile(SlotMixed, DupOut) && DupOut.Num() == 1;
				Check(bMissing && bCorruptRejected && bMixed && bDup,
					TEXT("Stage 5 persistence: ParseFile handles missing slots, corrupt JSON, mixed corrupt/valid entries and duplicate structure ids safely"));

				IFileManager::Get().DeleteDirectory(*DirSrc, false, true);
				IFileManager::Get().DeleteDirectory(*DirDst, false, true);
				IFileManager::Get().DeleteDirectory(*DirMixed, false, true);
				TestSub->RemoveFromRoot();
			}
		}

		// ---- inventory slot helpers (Stage 5 ServerTakeFromSlot / ServerPutToSlot / ServerPutToAnySlot / NotifyInventoryChanged)
		{
			UExoInventoryComponent* TestInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
			TestInv->AddToRoot();
			auto MakeStack = [](const TCHAR* Id, int32 Count)
			{
				FExoItemStack St;
				St.ItemId = FName(Id);
				St.Count = Count;
				return St;
			};
			const FExoItemDef* IronDef = ExoItems::Find(FName(TEXT("iron_ingot")));
			const FExoItemDef* StoneDef = ExoItems::Find(FName(TEXT("stone")));
			const int32 IronMax = IronDef ? FMath::Max(1, IronDef->MaxStack) : 99;
			const int32 StoneMax = StoneDef ? FMath::Max(1, StoneDef->MaxStack) : 99;

			int32 ChangeEvents = 0;
			TestInv->OnInventoryChanged.AddLambda([&ChangeEvents]() { ++ChangeEvents; });
			const bool bDefaultOk = TestInv->GetSlots().Num() == 48 && TestInv->CountItem(FName(TEXT("stone"))) == 0;

			// Seed slot 3 = stone x40, slot 7 = iron_ingot x10.
			TestInv->Slots[3] = MakeStack(TEXT("stone"), FMath::Min(40, StoneMax));
			TestInv->Slots[7] = MakeStack(TEXT("iron_ingot"), 10);
			const int32 StoneSeed = TestInv->Slots[3].Count;

			FExoItemStack Taken = MakeStack(TEXT("stale"), 77);
			const int32 EvTakeBefore = ChangeEvents;
			const bool bTakePartial = TestInv->ServerTakeFromSlot(3, 15, Taken) && Taken.ItemId == FName(TEXT("stone")) && Taken.Count == 15
				&& TestInv->Slots[3].Count == StoneSeed - 15 && TestInv->Slots[7].Count == 10;
			const bool bTakeSignal = ChangeEvents == EvTakeBefore + 1;
			const bool bTakeAll = TestInv->ServerTakeFromSlot(3, 999, Taken) && Taken.ItemId == FName(TEXT("stone")) && Taken.Count == StoneSeed - 15
				&& TestInv->Slots[3].IsEmpty() && TestInv->Slots[7].Count == 10;
			const int32 EvAfterTake = ChangeEvents;
			const bool bTakeEmpty = !TestInv->ServerTakeFromSlot(3, 5, Taken) && Taken.Count == 0 && Taken.IsEmpty() && ChangeEvents == EvAfterTake;
			const bool bTakeInvalid = !TestInv->ServerTakeFromSlot(-1, 5, Taken) && !TestInv->ServerTakeFromSlot(48, 5, Taken) && !TestInv->ServerTakeFromSlot(7, 0, Taken)
				&& !TestInv->ServerTakeFromSlot(7, -3, Taken) && TestInv->Slots[7].Count == 10 && ChangeEvents == EvAfterTake;
			Check(bDefaultOk && bTakePartial && bTakeSignal && bTakeAll && bTakeEmpty && bTakeInvalid,
				TEXT("Stage 5 inventory: ServerTakeFromSlot removes up to Count from one slot atomically (partial, whole stack, empty/invalid/zero rejected, stale output cleared, change broadcast once)"));

			// Put into an empty slot.
			const int32 EvPutBefore = ChangeEvents;
			const int32 LeftEmpty = TestInv->ServerPutToSlot(3, MakeStack(TEXT("stone"), 30));
			const bool bPutEmpty = LeftEmpty == 0 && TestInv->Slots[3].ItemId == FName(TEXT("stone")) && TestInv->Slots[3].Count == 30 && ChangeEvents == EvPutBefore + 1;
			// Merge into a matching stack, capped at MaxStack.
			const int32 LeftMerge = TestInv->ServerPutToSlot(3, MakeStack(TEXT("stone"), StoneMax + 7));
			const int32 ExpectedAdded = FMath::Min(StoneMax - 30, StoneMax + 7);
			const bool bPutMerge = LeftMerge == (StoneMax + 7 - ExpectedAdded) && TestInv->Slots[3].Count == 30 + ExpectedAdded;
			// Different item in an occupied slot: rejected, nothing changes.
			const int32 EvBeforeMismatch = ChangeEvents;
			const int32 LeftMismatch = TestInv->ServerPutToSlot(3, MakeStack(TEXT("iron_ingot"), 5));
			const bool bPutMismatch = LeftMismatch == 5 && TestInv->Slots[3].ItemId == FName(TEXT("stone")) && TestInv->Slots[3].Count == 30 + ExpectedAdded && ChangeEvents == EvBeforeMismatch;
			// Merge iron into slot 7 up to MaxStack, keep the leftover.
			const int32 LeftIron = TestInv->ServerPutToSlot(7, MakeStack(TEXT("iron_ingot"), IronMax + 25));
			const bool bPutIron = LeftIron == 10 + IronMax + 25 - IronMax && TestInv->Slots[7].Count == IronMax;
			// Invalid slot / empty stack / zero count.
			const int32 EvBeforeInvalid = ChangeEvents;
			const bool bPutInvalid = TestInv->ServerPutToSlot(-1, MakeStack(TEXT("stone"), 5)) == 5
				&& TestInv->ServerPutToSlot(48, MakeStack(TEXT("stone"), 5)) == 5
				&& TestInv->ServerPutToSlot(10, MakeStack(TEXT("stone"), 0)) == 0
				&& TestInv->ServerPutToSlot(10, FExoItemStack()) == 0
				&& TestInv->Slots[10].IsEmpty() && ChangeEvents == EvBeforeInvalid;
			Check(bPutEmpty && bPutMerge && bPutMismatch && bPutIron && bPutInvalid,
				FString::Printf(TEXT("Stage 5 inventory: ServerPutToSlot fills empty slots, merges matching stacks up to MaxStack (stone %d, iron %d) and returns leftover; mismatched/invalid targets untouched"), StoneMax, IronMax));

			// ServerPutToAnySlot: tops up the matching stack first (slot 7), then spills the remainder into the first
			// empty slot (0); a second item goes into the next empty slot (1); full inventory -> leftover untouched.
			FExoItemStack DrainTaken;
			TestInv->ServerTakeFromSlot(7, 5, DrainTaken);
			const int32 LeftAny1 = TestInv->ServerPutToAnySlot(MakeStack(TEXT("iron_ingot"), 10));
			const int32 LeftAny2 = TestInv->ServerPutToAnySlot(MakeStack(TEXT("copper_ingot"), 12));
			const bool bLeftAnyOk = DrainTaken.Count == 5 && LeftAny1 == 0 && TestInv->Slots[7].Count == IronMax
				&& TestInv->Slots[0].ItemId == FName(TEXT("iron_ingot")) && TestInv->Slots[0].Count == 5
				&& LeftAny2 == 0 && TestInv->Slots[1].ItemId == FName(TEXT("copper_ingot")) && TestInv->Slots[1].Count == 12;
			// Fill every slot completely, then overflow must come back untouched and without a change broadcast.
			for (int32 I = 0; I < TestInv->Slots.Num(); ++I)
			{
				TestInv->Slots[I] = MakeStack(TEXT("stone"), StoneMax);
			}
			const int32 EvFullBefore = ChangeEvents;
			const int32 LeftFull = TestInv->ServerPutToAnySlot(MakeStack(TEXT("stone"), 5));
			const bool bPutAny = bLeftAnyOk && LeftFull == 5 && ChangeEvents == EvFullBefore;
			Check(bPutAny, TEXT("Stage 5 inventory: ServerPutToAnySlot tops up existing stacks, then uses the first empty slot, and returns the leftover without changes when the inventory is full"));

			// NotifyInventoryChanged broadcasts + is safe on a default-constructed component (no world/BeginPlay).
			const int32 EvNotifyBefore = ChangeEvents;
			TestInv->NotifyInventoryChanged();
			Check(ChangeEvents == EvNotifyBefore + 1, TEXT("Stage 5 inventory: NotifyInventoryChanged broadcasts OnInventoryChanged exactly once (safe without world/BeginPlay)"));
			TestInv->RemoveFromRoot();
		}

		// ---- hotbar block pinning + auto-hotbar rule (tools & edible items only) (Stage 5 follow-up, Agent MP)
		{
			ExoBlocks::EnsureInit();
			auto MakeHotbarStack = [](const TCHAR* Id, int32 Count)
			{
				FExoItemStack St;
				St.ItemId = FName(Id);
				St.Count = Count;
				return St;
			};
			UExoInventoryComponent* PinInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
			PinInv->AddToRoot();
			int32 PinEvents = 0;
			PinInv->OnHotbarChanged.AddLambda([&PinEvents]() { ++PinEvents; });

			bool bPinDefault = PinInv->HotbarBlockIds.Num() == UExoInventoryComponent::NumHotbar;
			for (int32 I = 0; I < UExoInventoryComponent::NumHotbar; ++I)
			{
				bPinDefault &= PinInv->GetHotbarBlockId(I).IsNone() && PinInv->GetHotbarSlot(I) == INDEX_NONE;
			}
			bPinDefault &= PinInv->GetHotbarBlockId(-1).IsNone() && PinInv->GetHotbarBlockId(8).IsNone();
			Check(bPinDefault, TEXT("Stage 5 hotbar: default inventory has 8 empty hotbar cells and 8 unpinned block cells (GetHotbarBlockId -> None for empty/invalid cells)"));

			// Pin a block; re-pinning the same block moves the pin; unknown block ids and bad cells are rejected.
			const int32 EvPin0 = PinEvents;
			PinInv->RequestAssignBlockHotbar(2, FName(TEXT("wood_wall")));
			const bool bPinOk = PinInv->GetHotbarBlockId(2) == FName(TEXT("wood_wall")) && PinInv->GetHotbarSlot(2) == INDEX_NONE && PinEvents == EvPin0 + 1;
			PinInv->RequestAssignBlockHotbar(5, FName(TEXT("wood_wall")));
			const bool bPinMoved = PinInv->GetHotbarBlockId(2).IsNone() && PinInv->GetHotbarBlockId(5) == FName(TEXT("wood_wall"));
			const int32 EvPin1 = PinEvents;
			PinInv->RequestAssignBlockHotbar(3, FName(TEXT("definitely_not_a_block")));
			PinInv->RequestAssignBlockHotbar(-1, FName(TEXT("stone_floor")));
			PinInv->RequestAssignBlockHotbar(8, FName(TEXT("stone_floor")));
			PinInv->RequestAssignBlockHotbar(3, NAME_None);
			const bool bPinRejected = PinInv->GetHotbarBlockId(3).IsNone() && PinInv->GetHotbarBlockId(5) == FName(TEXT("wood_wall")) && PinEvents == EvPin1;
			Check(bPinOk && bPinMoved && bPinRejected, TEXT("Stage 5 hotbar: RequestAssignBlockHotbar pins a valid block, moves the pin when the same block is pinned elsewhere, and rejects unknown ids / invalid cells"));

			// Item binding replaces the pin; pinning replaces the item binding (the item stays in its slot).
			PinInv->Slots[6] = MakeHotbarStack(TEXT("plank"), 5);
			PinInv->RequestAssignHotbar(5, 6);
			const bool bSwap1 = PinInv->GetHotbarSlot(5) == 6 && PinInv->GetHotbarBlockId(5).IsNone();
			PinInv->RequestAssignBlockHotbar(5, FName(TEXT("stone_floor")));
			const bool bSwap2 = PinInv->GetHotbarBlockId(5) == FName(TEXT("stone_floor")) && PinInv->GetHotbarSlot(5) == INDEX_NONE
				&& PinInv->Slots[6].ItemId == FName(TEXT("plank")) && PinInv->Slots[6].Count == 5;
			bool bNoOtherRef = true;
			for (int32 I = 0; I < UExoInventoryComponent::NumHotbar; ++I)
			{
				bNoOtherRef &= PinInv->GetHotbarSlot(I) != 6;
			}
			Check(bSwap1 && bSwap2 && bNoOtherRef, TEXT("Stage 5 hotbar: a cell is either an item binding or a pinned block (item binding clears the pin; pinning clears the item binding but keeps the item in its slot)"));

			// ClearHotbar clears both binding kinds; clearing an empty/invalid cell does not broadcast.
			PinInv->RequestAssignBlockHotbar(1, FName(TEXT("wood_wall")));
			PinInv->RequestAssignHotbar(4, 6);
			PinInv->RequestClearHotbar(4);
			const bool bClearItem = PinInv->GetHotbarSlot(4) == INDEX_NONE && PinInv->GetHotbarBlockId(4).IsNone() && PinInv->Slots[6].Count == 5;
			PinInv->RequestClearHotbar(1);
			const bool bClearBlock = PinInv->GetHotbarBlockId(1).IsNone();
			const int32 EvClearEmpty = PinEvents;
			PinInv->RequestClearHotbar(1);
			PinInv->RequestClearHotbar(-1);
			PinInv->RequestClearHotbar(8);
			const bool bClearEmpty = PinEvents == EvClearEmpty;
			// Server_AssignHotbar(INDEX_NONE) and Server_AssignHotbar(slot) clear pinned blocks in that cell too.
			PinInv->RequestAssignBlockHotbar(0, FName(TEXT("wood_floor")));
			PinInv->RequestAssignHotbar(0, INDEX_NONE);
			const bool bAssignNoneClearsPin = PinInv->GetHotbarBlockId(0).IsNone();
			PinInv->RequestAssignBlockHotbar(0, FName(TEXT("wood_floor")));
			PinInv->RequestAssignHotbar(0, 6);
			const bool bAssignSlotClearsPin = PinInv->GetHotbarBlockId(0).IsNone() && PinInv->GetHotbarSlot(0) == 6;
			PinInv->RequestAssignHotbar(0, INDEX_NONE);
			Check(bClearItem && bClearBlock && bClearEmpty && bAssignNoneClearsPin && bAssignSlotClearsPin,
				TEXT("Stage 5 hotbar: RequestClearHotbar clears item bindings and pinned blocks (the item stays in its slot; empty/invalid cells are ignored) and AssignHotbar clears a pinned block in that cell"));

			// SwapHotbar swaps either binding kind; pinning a block that is already pinned in another cell moves the pin.
			PinInv->RequestAssignBlockHotbar(1, FName(TEXT("wood_wall")));
			PinInv->RequestAssignBlockHotbar(2, FName(TEXT("stone_floor"))); // dedupe: the stone_floor pin in cell 5 is removed
			const bool bPinDedupe = PinInv->GetHotbarBlockId(5).IsNone() && PinInv->GetHotbarBlockId(2) == FName(TEXT("stone_floor"));
			PinInv->RequestAssignHotbar(3, 6);
			PinInv->RequestSwapHotbar(1, 3);
			const bool bSwapA = PinInv->GetHotbarBlockId(3) == FName(TEXT("wood_wall")) && PinInv->GetHotbarSlot(3) == INDEX_NONE
				&& PinInv->GetHotbarSlot(1) == 6 && PinInv->GetHotbarBlockId(1).IsNone();
			PinInv->RequestSwapHotbar(3, 2);
			const bool bSwapB = PinInv->GetHotbarBlockId(2) == FName(TEXT("wood_wall")) && PinInv->GetHotbarBlockId(3) == FName(TEXT("stone_floor"));
			Check(bPinDedupe && bSwapA && bSwapB, TEXT("Stage 5 hotbar: SwapHotbar swaps pinned blocks and item bindings between cells; a block pinned in another cell moves instead of duplicating"));

			// Final PinInv state: Hotbar[1] = slot 6 (plank), pinned blocks: cell 2 wood_wall, cell 3 stone_floor, all other cells empty.
			const FString PinJson = PinInv->ExportStateJson();
			UExoInventoryComponent* RestoredInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
			RestoredInv->AddToRoot();
			const bool bRestoreOk = RestoredInv->ImportStateJson(PinJson);
			const bool bPinJsonHasBlocks = PinJson.Contains(TEXT("\"hotbarBlocks\""));
			const FString PinReExport = RestoredInv->ExportStateJson();
			const bool bReExportEqual = PinReExport == PinJson;
			const bool bCellsOk = RestoredInv->HotbarBlockIds.Num() == UExoInventoryComponent::NumHotbar
				&& RestoredInv->GetHotbarSlot(1) == 6 && RestoredInv->GetHotbarBlockId(2) == FName(TEXT("wood_wall"))
				&& RestoredInv->GetHotbarBlockId(3) == FName(TEXT("stone_floor"))
				&& RestoredInv->GetHotbarBlockId(0).IsNone() && RestoredInv->GetHotbarBlockId(5).IsNone() && RestoredInv->GetHotbarBlockId(6).IsNone()
				&& RestoredInv->GetSlot(6).ItemId == FName(TEXT("plank")) && RestoredInv->GetSlot(6).Count == 5;
			const bool bRestoreMatch = bRestoreOk && bPinJsonHasBlocks && bReExportEqual && bCellsOk;
			// Old saves without hotbarBlocks -> all cells None; hotbar items preserved.
			UExoInventoryComponent* OldInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
			OldInv->AddToRoot();
			const bool bOldSaveOk = OldInv->ImportStateJson(TEXT("{\"version\":1,\"slots\":[{\"id\":\"tool_axe\",\"count\":1},{\"id\":\"berries\",\"count\":6}],\"hotbar\":[0,-1,-1,-1,-1,-1,-1,-1],\"selected\":0}"));
			bool bOldNone = bOldSaveOk && OldInv->GetHotbarSlot(0) == 0 && OldInv->HotbarBlockIds.Num() == UExoInventoryComponent::NumHotbar;
			for (int32 I = 0; I < UExoInventoryComponent::NumHotbar; ++I)
			{
				bOldNone &= OldInv->GetHotbarBlockId(I).IsNone();
			}
			// Corrupt/partial hotbarBlocks: item binding wins, unknown block skipped, duplicate pin dropped.
			UExoInventoryComponent* MixedInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
			MixedInv->AddToRoot();
			const bool bMixedOk = MixedInv->ImportStateJson(TEXT("{\"version\":1,\"slots\":[{\"id\":\"plank\",\"count\":5}],\"hotbar\":[0,-1,-1,-1,-1,-1,-1,-1],\"hotbarBlocks\":[\"wood_wall\",\"wood_wall\",\"missing_block_id\",\"stone_floor\",\"\",\"\",\"\",\"\"],\"selected\":0}"));
			const bool bMixedHotbar = bMixedOk && MixedInv->GetHotbarSlot(0) == 0 && MixedInv->GetHotbarBlockId(0).IsNone()
				&& MixedInv->GetHotbarBlockId(1) == FName(TEXT("wood_wall")) && MixedInv->GetHotbarBlockId(2).IsNone()
				&& MixedInv->GetHotbarBlockId(3) == FName(TEXT("stone_floor"));
			if (!(bRestoreMatch && bOldNone && bMixedHotbar))
			{
				UE_LOG(LogExoWorld, Warning, TEXT("Stage 5 hotbar persist debug: restoreOk=%d hasBlocks=%d reExportEqual=%d cellsOk=%d oldOk=%d oldNone=%d mixedOk=%d mixed=%d"),
					bRestoreOk ? 1 : 0, bPinJsonHasBlocks ? 1 : 0, bReExportEqual ? 1 : 0, bCellsOk ? 1 : 0,
					bOldSaveOk ? 1 : 0, bOldNone ? 1 : 0, bMixedOk ? 1 : 0, bMixedHotbar ? 1 : 0);
				UE_LOG(LogExoWorld, Warning, TEXT("  PinJson: %s"), *PinJson.Replace(TEXT("\r"), TEXT("")).Replace(TEXT("\n"), TEXT(" ")).Replace(TEXT("\t"), TEXT("")));
			}
			Check(bRestoreMatch && bOldNone && bMixedHotbar,
				TEXT("Stage 5 hotbar: persistence round-trips hotbarBlocks (item bindings + pinned blocks); old saves without hotbarBlocks load with no pins; unknown/duplicate/colliding block pins are dropped safely"));
			OldInv->RemoveFromRoot();
			MixedInv->RemoveFromRoot();

			// Auto hotbar rule: only tools and edible items auto-bind, into free cells only (pinned cells are skipped).
			UExoInventoryComponent* AutoInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
			AutoInv->AddToRoot();
			AutoInv->RequestAssignBlockHotbar(0, FName(TEXT("wood_wall"))); // cell 0 is pinned -> skipped by auto-bind
			AutoInv->GrantItem(FName(TEXT("tool_axe")), 1);
			AutoInv->GrantItem(FName(TEXT("plank")), 24);
			AutoInv->GrantItem(FName(TEXT("stone")), 48);
			AutoInv->GrantItem(FName(TEXT("berries")), 6);
			AutoInv->GrantItem(FName(TEXT("mushroom")), 3);
			AutoInv->GrantItem(FName(TEXT("iron_ore")), 8);
			AutoInv->GrantItem(FName(TEXT("tool_pickaxe")), 1);
			AutoInv->GrantItem(FName(TEXT("tool_mallet")), 1);
			AutoInv->GrantItem(FName(TEXT("frame")), 8);
			AutoInv->GrantItem(FName(TEXT("berries")), 6); // merges into the existing stack; no new cell
			auto SlotItemAt = [AutoInv](int32 Cell) -> FName
			{
				const int32 SlotIdx = AutoInv->GetHotbarSlot(Cell);
				return AutoInv->GetSlots().IsValidIndex(SlotIdx) ? AutoInv->GetSlots()[SlotIdx].ItemId : NAME_None;
			};
			bool bAutoCells = AutoInv->GetHotbarBlockId(0) == FName(TEXT("wood_wall")) && AutoInv->GetHotbarSlot(0) == INDEX_NONE;
			bAutoCells &= SlotItemAt(1) == FName(TEXT("tool_axe"));
			bAutoCells &= SlotItemAt(2) == FName(TEXT("berries"));
			bAutoCells &= SlotItemAt(3) == FName(TEXT("mushroom"));
			bAutoCells &= SlotItemAt(4) == FName(TEXT("tool_pickaxe"));
			bAutoCells &= SlotItemAt(5) == FName(TEXT("tool_mallet"));
			bAutoCells &= AutoInv->GetHotbarSlot(6) == INDEX_NONE && AutoInv->GetHotbarBlockId(6).IsNone();
			bAutoCells &= AutoInv->GetHotbarSlot(7) == INDEX_NONE && AutoInv->GetHotbarBlockId(7).IsNone();
			bAutoCells &= ExoItems::IsEdible(FName(TEXT("berries"))) && ExoItems::IsEdible(FName(TEXT("mushroom"))) && !ExoItems::IsEdible(FName(TEXT("plank")));
			int32 NonAutoBound = 0;
			for (int32 Cell = 0; Cell < UExoInventoryComponent::NumHotbar; ++Cell)
			{
				const FName Item = SlotItemAt(Cell);
				NonAutoBound += (Item == FName(TEXT("plank")) || Item == FName(TEXT("stone")) || Item == FName(TEXT("iron_ore")) || Item == FName(TEXT("frame"))) ? 1 : 0;
			}
			bAutoCells &= NonAutoBound == 0;
			Check(bAutoCells, TEXT("Stage 5 hotbar: auto hotbar binds only tools and edible items (tool_axe, berries, mushroom, tool_pickaxe, tool_mallet) into free cells, skips pinned cells and never auto-binds resources/ores/frames"));
			PinInv->RemoveFromRoot();
			RestoredInv->RemoveFromRoot();
			AutoInv->RemoveFromRoot();
		}
	}

	// ================================================================ Stage 5.2: data tables (Agent DATA)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.2: components, advanced assembler, new blocks, wind ---"));

		// ---- item registry: 51 items / 13 player recipes; 16 components with RU/EN names, mass, icon and world mesh
		const TArray<FExoItemDef>& AllItems52 = ExoItems::All();
		Check(AllItems52.Num() == 56 && ExoItems::Recipes().Num() == 14,
			FString::Printf(TEXT("Stage 5.2/5.8 data: item registry = 56 items (40 base + 11 Stage 5.2 components + 4 Stage 5.8 silicon-chain components + flashlight tool), player recipes = 14 (%d items, %d recipes)"), AllItems52.Num(), ExoItems::Recipes().Num()));

		struct FComp52 { const TCHAR* Id; const TCHAR* Icon; const TCHAR* Ru; const TCHAR* En; float Mass; };
		const FComp52 Comps52[] = {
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
		int32 BadComp52 = 0;
		int32 CompWithMesh = 0;
		for (const FComp52& C : Comps52)
		{
			const FExoItemDef* D = ExoItems::Find(FName(C.Id));
			const FString WantMesh = FString::Printf(TEXT("/Game/Components/Meshes/SM_Comp_%s.SM_Comp_%s"), C.Id, C.Id);
			if (!D || D->Category != EExoItemCategory::Component || D->IconId != FName(C.Icon) || D->MaxStack != 99
				|| !FMath::IsNearlyEqual(D->MassKg, C.Mass, 0.001f) || D->MassKg < 0.3f || D->MassKg > 6.0f
				|| D->Name != FString(C.Ru) || D->WorldMeshPath != WantMesh || D->Description.IsEmpty())
			{
				++BadComp52;
			}
			if (D && !D->WorldMeshPath.IsEmpty())
			{
				++CompWithMesh;
			}
		}
		Check(BadComp52 == 0 && CompWithMesh == 16,
			FString::Printf(TEXT("Stage 5.2 data: 16 components — steel_plate renamed Металлическая пластина / Metal Plate, wire = Провод / Wire, 11 new items with comp_<id> icons, mass 0.3-6 kg, WorldMeshPath /Game/Components/Meshes/SM_Comp_<id> (%d bad, %d meshes)"), BadComp52, CompWithMesh));
		int32 NewIconOk = 0;
		for (int32 i = 5; i < static_cast<int32>(UE_ARRAY_COUNT(Comps52)); ++i)
		{
			const FExoItemDef* D = ExoItems::Find(FName(Comps52[i].Id));
			const FString WantIcon = FString::Printf(TEXT("comp_%s"), Comps52[i].Id);
			if (D && D->IconId == FName(*WantIcon))
			{
				++NewIconOk;
			}
		}
		Check(NewIconOk == 11, FString::Printf(TEXT("Stage 5.2 data: 11 new component items use IconId comp_<id> (metal_pipe, metal_grid, copper_coil, bearing, fasteners, servo_drive, energy_cell, composite_plate, philonite_core, gyro_stabilizer, ion_thruster; %d ok)"), NewIconOk));
		int32 MeshPathOk = 0;
		for (const FComp52& C : Comps52)
		{
			const FExoItemDef* D = ExoItems::Find(FName(C.Id));
			if (D && D->WorldMeshPath == FString::Printf(TEXT("/Game/Components/Meshes/SM_Comp_%s.SM_Comp_%s"), C.Id, C.Id))
			{
				++MeshPathOk;
			}
		}
		Check(MeshPathOk == 16, FString::Printf(TEXT("Stage 5.2 data: all 16 component items have WorldMeshPath /Game/Components/Meshes/SM_Comp_<id>.SM_Comp_<id> (%d ok)"), MeshPathOk));
		const FExoItemDef* Steel52 = ExoItems::Find(FName(TEXT("steel_plate")));
		const FExoItemDef* Wire52 = ExoItems::Find(FName(TEXT("wire")));
		Check(Steel52 && Steel52->Name == FString(TEXT("Металлическая пластина")) && Wire52 && Wire52->Name == FString(TEXT("Провод"))
			&& Steel52->MassKg >= 0.3f && Wire52->MassKg >= 0.3f && Steel52->MassKg <= 6.0f && Wire52->MassKg <= 6.0f,
			TEXT("Stage 5.2 data: steel_plate renamed «Металлическая пластина» / Metal Plate (3.0 kg), wire = «Провод» / Wire (0.3 kg)"));
		int32 RegNamesOk = 0, RareNamesOk = 0;
		for (int32 i = 5; i < 10; ++i)
		{
			const FExoItemDef* D = ExoItems::Find(FName(Comps52[i].Id));
			RegNamesOk += (D && D->Name == FString(Comps52[i].Ru) && D->Description.Contains(TEXT(".")) && D->Category == EExoItemCategory::Component) ? 1 : 0;
		}
		for (int32 i = 10; i < 16; ++i)
		{
			const FExoItemDef* D = ExoItems::Find(FName(Comps52[i].Id));
			RareNamesOk += (D && D->Name == FString(Comps52[i].Ru) && D->Description.Contains(TEXT(".")) && D->Category == EExoItemCategory::Component) ? 1 : 0;
		}
		Check(RegNamesOk == 5, FString::Printf(TEXT("Stage 5.2 data: 5 new regular components — Металлическая труба, Металлическая решётка, Медная катушка, Подшипник, Крепёж (%d ok)"), RegNamesOk));
		Check(RareNamesOk == 6, FString::Printf(TEXT("Stage 5.2 data: 6 rare components — Сервопривод, Энергоячейка, Композитная пластина, Филонитовое ядро, Гиростабилизатор, Ионный двигатель (%d ok)"), RareNamesOk));
		// EN display names via language switch
		const EExoLanguage SaveLang52 = ExoLoc::GetLanguage();
		ExoLoc::SetLanguage(EExoLanguage::English);
		int32 BadEnNames = 0;
		for (const FComp52& C : Comps52)
		{
			if (ExoItems::DisplayName(FName(C.Id)) != FString(C.En) || ExoItems::Description(FName(C.Id)).IsEmpty())
			{
				++BadEnNames;
			}
		}
		ExoLoc::SetLanguage(SaveLang52);
		Check(BadEnNames == 0, FString::Printf(TEXT("Stage 5.2 data: English component names resolve (Metal Plate, Metal Pipe, Metal Grating, Copper Coil, Bearing, Fasteners, Servo Drive, Energy Cell, Composite Plate, Philonite Core, Gyro Stabilizer, Ion Thruster; %d bad)"), BadEnNames));

		// ---- updated drill recipes using rare components
		auto CraftIs52 = [](const TCHAR* RecipeId, const TCHAR* Result, int32 Count, std::initializer_list<TPair<const TCHAR*, int32>> Ings) -> bool
		{
			const FExoCraftRecipe* R = ExoItems::FindRecipe(FName(RecipeId));
			if (!R || R->ResultItemId != FName(Result) || R->ResultCount != Count || R->Ingredients.Num() != static_cast<int32>(Ings.size()))
			{
				return false;
			}
			for (const TPair<const TCHAR*, int32>& E : Ings)
			{
				bool bFound = false;
				for (const FExoCraftIngredient& I : R->Ingredients)
				{
					if (I.ItemId == FName(E.Key) && I.Count == E.Value) { bFound = true; break; }
				}
				if (!bFound) return false;
			}
			return true;
		};
		Check(CraftIs52(TEXT("tool_tunnel"), TEXT("tool_tunnel"), 1, { {TEXT("iron_ingot"), 3}, {TEXT("gear"), 2}, {TEXT("circuit"), 1}, {TEXT("motor"), 1}, {TEXT("servo_drive"), 1} }),
			TEXT("Stage 5.2 data: tunnel cutter recipe = 3 iron_ingot + 2 gear + circuit + motor + servo_drive"));
		Check(CraftIs52(TEXT("tool_directional"), TEXT("tool_directional"), 1, { {TEXT("steel_plate"), 2}, {TEXT("gear"), 2}, {TEXT("circuit"), 2}, {TEXT("motor"), 1}, {TEXT("energy_cell"), 1}, {TEXT("composite_plate"), 1}, {TEXT("servo_drive"), 1} }),
			TEXT("Stage 5.2 data: directional drill recipe = 2 metal plate + 2 gear + 2 circuit + motor + energy cell + composite plate + servo drive"));
		Check(CraftIs52(TEXT("tool_borer"), TEXT("tool_borer"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1} })
			&& CraftIs52(TEXT("tool_widebore"), TEXT("tool_widebore"), 1, { {TEXT("stick"), 2}, {TEXT("iron_ingot"), 2}, {TEXT("gear"), 1}, {TEXT("circuit"), 1} }),
			TEXT("Stage 5.2 data: pulse borer (2 stick+2 iron_ingot+gear) and wide bore (+circuit) recipes unchanged"));

		// ---- industry recipes: 23 = 7 refiner + 10 regular + 6 rare
		ExoIndustry::EnsureInit();
		ExoBlocks::EnsureInit();
		int32 RefCnt = 0, RegCnt = 0, RareCnt = 0;
		for (const FExoMachineRecipe& R : ExoIndustry::Recipes())
		{
			if (ExoIndustry::IsRefinerRecipe(R)) ++RefCnt;
			else if (ExoIndustry::IsAdvancedRecipe(R)) ++RareCnt;
			else if (ExoIndustry::IsAssemblerRecipe(R)) ++RegCnt;
		}
		Check(RefCnt == 9 && RegCnt == 12 && RareCnt == 7 && ExoIndustry::Recipes().Num() == 28,
			FString::Printf(TEXT("Stage 5.2/5.8 data: industry recipes = 28 (9 refiner + 12 regular assembler + 7 rare assembler_advanced; actual %d/%d/%d/%d)"), RefCnt, RegCnt, RareCnt, ExoIndustry::Recipes().Num()));
		auto MachineRecipeIs = [](const TCHAR* Id, const TCHAR* Machine, const TCHAR* Output, int32 OutCount, float Time, float Power, std::initializer_list<TPair<const TCHAR*, int32>> Ings) -> bool
		{
			const FExoMachineRecipe* R = ExoIndustry::FindRecipe(FName(Id));
			if (!R || R->Machine != FName(Machine) || R->OutputItem != FName(Output) || R->OutputCount != OutCount
				|| !FMath::IsNearlyEqual(R->TimeSeconds, Time, 0.001f) || !FMath::IsNearlyEqual(R->PowerW, Power, 0.001f))
			{
				return false;
			}
			TArray<FExoCraftIngredient> Got;
			ExoIndustry::GetRecipeIngredients(*R, Got);
			if (Got.Num() != static_cast<int32>(Ings.size())) return false;
			for (const TPair<const TCHAR*, int32>& E : Ings)
			{
				bool bFound = false;
				for (const FExoCraftIngredient& I : Got)
				{
					if (I.ItemId == FName(E.Key) && I.Count == E.Value) { bFound = true; break; }
				}
				if (!bFound) return false;
			}
			return true;
		};
		const bool bRefinerKept = MachineRecipeIs(TEXT("refine_iron"), TEXT("refiner"), TEXT("iron_ingot"), 1, 3.0f, 25.0f, { {TEXT("iron_ore"), 2} })
			&& MachineRecipeIs(TEXT("refine_copper"), TEXT("refiner"), TEXT("copper_ingot"), 1, 3.0f, 25.0f, { {TEXT("copper_ore"), 2} })
			&& MachineRecipeIs(TEXT("refine_gold"), TEXT("refiner"), TEXT("gold_ingot"), 1, 4.0f, 30.0f, { {TEXT("gold_ore"), 2} })
			&& MachineRecipeIs(TEXT("refine_silver"), TEXT("refiner"), TEXT("silver_ingot"), 1, 4.0f, 30.0f, { {TEXT("silver_ore"), 2} })
			&& MachineRecipeIs(TEXT("refine_uranium"), TEXT("refiner"), TEXT("uranium_ingot"), 1, 5.0f, 35.0f, { {TEXT("uranium_ore"), 3} })
			&& MachineRecipeIs(TEXT("refine_cobalt"), TEXT("refiner"), TEXT("cobalt_ingot"), 1, 5.0f, 35.0f, { {TEXT("cobalt_ore"), 3} })
			&& MachineRecipeIs(TEXT("refine_philonite"), TEXT("refiner"), TEXT("philonite_ingot"), 1, 6.0f, 40.0f, { {TEXT("philonite_ore"), 3} });
		Check(bRefinerKept, TEXT("Stage 5.2 data: all 7 refiner recipes unchanged (2-3 ore -> 1 ingot, 3-6 s, 25-40 W)"));
		const bool bReg52 =
			MachineRecipeIs(TEXT("asm_gear"), TEXT("assembler"), TEXT("gear"), 1, 2.0f, 20.0f, { {TEXT("iron_ingot"), 1} })
			&& MachineRecipeIs(TEXT("asm_wire"), TEXT("assembler"), TEXT("wire"), 2, 2.0f, 20.0f, { {TEXT("copper_ingot"), 1} })
			&& MachineRecipeIs(TEXT("asm_steel_plate"), TEXT("assembler"), TEXT("steel_plate"), 1, 3.0f, 25.0f, { {TEXT("iron_ingot"), 2} })
			&& MachineRecipeIs(TEXT("asm_metal_pipe"), TEXT("assembler"), TEXT("metal_pipe"), 1, 3.0f, 25.0f, { {TEXT("steel_plate"), 2} })
			&& MachineRecipeIs(TEXT("asm_metal_grid"), TEXT("assembler"), TEXT("metal_grid"), 1, 2.0f, 20.0f, { {TEXT("steel_plate"), 1}, {TEXT("wire"), 1} })
			&& MachineRecipeIs(TEXT("asm_copper_coil"), TEXT("assembler"), TEXT("copper_coil"), 1, 3.0f, 25.0f, { {TEXT("copper_ingot"), 2}, {TEXT("wire"), 1} })
			&& MachineRecipeIs(TEXT("asm_circuit"), TEXT("assembler"), TEXT("circuit"), 1, 4.0f, 30.0f, { {TEXT("gold_ingot"), 1}, {TEXT("wire"), 2}, {TEXT("silicon"), 1} })
			&& MachineRecipeIs(TEXT("asm_bearing"), TEXT("assembler"), TEXT("bearing"), 1, 3.0f, 25.0f, { {TEXT("steel_plate"), 1}, {TEXT("gear"), 1} })
			&& MachineRecipeIs(TEXT("asm_fasteners"), TEXT("assembler"), TEXT("fasteners"), 4, 2.0f, 20.0f, { {TEXT("steel_plate"), 1} })
			&& MachineRecipeIs(TEXT("asm_motor"), TEXT("assembler"), TEXT("motor"), 1, 5.0f, 35.0f, { {TEXT("gear"), 1}, {TEXT("copper_coil"), 1}, {TEXT("steel_plate"), 1} })
			&& MachineRecipeIs(TEXT("asm_glass"), TEXT("assembler"), TEXT("glass"), 1, 3.0f, 25.0f, { {TEXT("silicon"), 2} })
			&& MachineRecipeIs(TEXT("asm_solar_cell"), TEXT("assembler"), TEXT("solar_cell"), 2, 3.0f, 25.0f, { {TEXT("silicon"), 2}, {TEXT("wire"), 1} });
		Check(bReg52, TEXT("Stage 5.2/5.8 data: 12 regular assembler recipes exact (gear, wire x2, metal plate, metal pipe, metal grating, copper coil, circuit = gold_ingot+2 wire+silicon, bearing, fasteners x4, motor = gear+copper_coil+steel_plate, glass = 2 silicon, solar_cell x2 = 2 silicon+wire)"));
		const bool bRare52 =
			MachineRecipeIs(TEXT("asm_servo_drive"), TEXT("assembler_advanced"), TEXT("servo_drive"), 1, 8.0f, 50.0f, { {TEXT("motor"), 1}, {TEXT("gear"), 1}, {TEXT("circuit"), 1}, {TEXT("wire"), 1} })
			&& MachineRecipeIs(TEXT("asm_energy_cell"), TEXT("assembler_advanced"), TEXT("energy_cell"), 1, 10.0f, 55.0f, { {TEXT("uranium_ingot"), 1}, {TEXT("cobalt_ingot"), 1}, {TEXT("circuit"), 1}, {TEXT("wire"), 2} })
			&& MachineRecipeIs(TEXT("asm_composite_plate"), TEXT("assembler_advanced"), TEXT("composite_plate"), 1, 8.0f, 50.0f, { {TEXT("steel_plate"), 2}, {TEXT("cobalt_ingot"), 1}, {TEXT("metal_grid"), 1} })
			&& MachineRecipeIs(TEXT("asm_philonite_core"), TEXT("assembler_advanced"), TEXT("philonite_core"), 1, 12.0f, 65.0f, { {TEXT("philonite_ingot"), 1}, {TEXT("energy_cell"), 1}, {TEXT("circuit"), 1}, {TEXT("wire"), 2} })
			&& MachineRecipeIs(TEXT("asm_gyro_stabilizer"), TEXT("assembler_advanced"), TEXT("gyro_stabilizer"), 1, 10.0f, 60.0f, { {TEXT("motor"), 1}, {TEXT("bearing"), 2}, {TEXT("servo_drive"), 1}, {TEXT("circuit"), 1} })
			&& MachineRecipeIs(TEXT("asm_ion_thruster"), TEXT("assembler_advanced"), TEXT("ion_thruster"), 1, 14.0f, 75.0f, { {TEXT("philonite_core"), 1}, {TEXT("composite_plate"), 1}, {TEXT("servo_drive"), 1}, {TEXT("metal_pipe"), 2}, {TEXT("circuit"), 1} })
			&& MachineRecipeIs(TEXT("asm_processor"), TEXT("assembler_advanced"), TEXT("processor"), 1, 8.0f, 50.0f, { {TEXT("silicon"), 2}, {TEXT("circuit"), 1}, {TEXT("wire"), 2} });
		Check(bRare52, TEXT("Stage 5.2/5.8 data: 7 rare assembler_advanced recipes exact (servo_drive, energy_cell, composite_plate, philonite_core, gyro_stabilizer, ion_thruster, processor = 2 silicon+circuit+2 wire with outputs/time/power)"));

		const FExoBlockDef* BlkRef52 = ExoBlocks::Find(FName(TEXT("refiner")));
		const FExoBlockDef* BlkAsm52 = ExoBlocks::Find(FName(TEXT("assembler")));
		const FExoBlockDef* BlkAdv52 = ExoBlocks::Find(FName(TEXT("assembler_advanced")));
		const FExoBlockDef* BlkBox52 = ExoBlocks::Find(FName(TEXT("container")));
		const FExoMachineRecipe* RecReg52 = ExoIndustry::FindRecipe(FName(TEXT("asm_metal_pipe")));
		const FExoMachineRecipe* RecRare52 = ExoIndustry::FindRecipe(FName(TEXT("asm_ion_thruster")));
		const FExoMachineRecipe* RecRef52 = ExoIndustry::FindRecipe(FName(TEXT("refine_iron")));
		const bool bApi52 = BlkRef52 && BlkAsm52 && BlkAdv52 && BlkBox52 && RecReg52 && RecRare52 && RecRef52
			&& ExoIndustry::IsAssemblerRecipe(*RecReg52) && ExoIndustry::IsAssemblerRecipe(*RecRare52) && !ExoIndustry::IsAssemblerRecipe(*RecRef52)
			&& ExoIndustry::IsAdvancedRecipe(*RecRare52) && !ExoIndustry::IsAdvancedRecipe(*RecReg52)
			&& ExoIndustry::RecipeAllowedForBlock(*BlkRef52, *RecRef52) && !ExoIndustry::RecipeAllowedForBlock(*BlkRef52, *RecReg52)
			&& ExoIndustry::RecipeAllowedForBlock(*BlkAsm52, *RecReg52) && !ExoIndustry::RecipeAllowedForBlock(*BlkAsm52, *RecRare52)
			&& ExoIndustry::RecipeAllowedForBlock(*BlkAdv52, *RecReg52) && ExoIndustry::RecipeAllowedForBlock(*BlkAdv52, *RecRare52) && !ExoIndustry::RecipeAllowedForBlock(*BlkAdv52, *RecRef52)
			&& !ExoIndustry::RecipeAllowedForBlock(*BlkBox52, *RecReg52)
			&& ExoIndustry::RecipesForBlock(*BlkRef52).Num() == 9 && ExoIndustry::RecipesForBlock(*BlkAsm52).Num() == 12
			&& ExoIndustry::RecipesForBlock(*BlkAdv52).Num() == 19 && ExoIndustry::RecipesForBlock(*BlkBox52).Num() == 0
			&& ExoIndustry::AssemblerRecipes().Num() == 19 && ExoIndustry::RecipesProducing(FName(TEXT("ion_thruster"))).Num() == 1
			&& ExoIndustry::RecipesProducing(FName(TEXT("glass"))).Num() == 1 && ExoIndustry::RecipesProducing(FName(TEXT("processor"))).Num() == 1
			&& ExoIndustry::RecipesProducing(FName(TEXT("solar_cell"))).Num() == 1
			&& ExoIndustry::IsRefinerInput(FName(TEXT("soil"))) && ExoIndustry::IsRefinerInput(FName(TEXT("sand"))) && !ExoIndustry::IsRefinerInput(FName(TEXT("silicon")))
			&& ExoIndustry::IsAssemblerIngredient(FName(TEXT("silicon"))) && !ExoIndustry::IsAssemblerIngredient(FName(TEXT("solar_cell"))) && !ExoIndustry::IsAssemblerIngredient(FName(TEXT("glass")))
			&& ExoIndustry::IsAssemblerIngredient(FName(TEXT("servo_drive"))) && ExoIndustry::IsAssemblerIngredient(FName(TEXT("philonite_ingot")));
		Check(bApi52, TEXT("Stage 5.2/5.8 data: recipe API — IsAdvancedRecipe, RecipeAllowedForBlock matrix (refiner 9, assembler 12 regular only, advanced 19, container 0), AssemblerRecipes 19, RecipesProducing(ion_thruster/glass/processor/solar_cell) 1/1/1/1, refiner inputs soil+sand (not silicon), silicon is an assembler ingredient"));

		// ---- blocks: 41 definitions (23 + 9 Stage 5.2 + pilot_seat + 6 vehicle + 2 glass Stage 5.8), new families/costs/ports/rotor
		const TArray<FExoBlockDef>& AllBlocks52 = ExoBlocks::All();
		Check(AllBlocks52.Num() == 54, FString::Printf(TEXT("Stage 5.2/5.4/5.6/5.8/6.0 data: block registry = 54 definitions (23 Stage 5 + 9 Stage 5.2 + pilot_seat Stage 5.4 + 6 vehicle blocks Stage 5.6 + 2 glass blocks + 2 light blocks (lamp, spotlight) + hydro_generator Stage 5.8 + 3 plates + 2 doors + garage_door + glass_window + 3 mech blocks Stage 6.0; %d actual)"), AllBlocks52.Num()));

		auto CostIs52 = [](const TCHAR* Id, int32 Grid, std::initializer_list<TPair<const TCHAR*, int32>> Expected) -> bool
		{
			const FExoBlockDef* D = ExoBlocks::Find(FName(Id));
			if (!D) return false;
			const TArray<FExoCraftIngredient>& Cost = (Grid == 0) ? D->CostBig : D->CostSmall;
			if (Cost.Num() != static_cast<int32>(Expected.size())) return false;
			for (const TPair<const TCHAR*, int32>& E : Expected)
			{
				bool bFound = false;
				for (const FExoCraftIngredient& I : Cost)
				{
					if (I.ItemId == FName(E.Key) && I.Count == E.Value) { bFound = true; break; }
				}
				if (!bFound) return false;
			}
			return true;
		};
		auto HasPorts52 = [](const TCHAR* Id, std::initializer_list<FIntVector> Dirs, bool bIn, bool bOut) -> bool
		{
			const FExoBlockDef* D = ExoBlocks::Find(FName(Id));
			if (!D || D->Ports.Num() != static_cast<int32>(Dirs.size())) return false;
			for (const FIntVector& Dir : Dirs)
			{
				bool bFound = false;
				for (const FExoPortDef& P : D->Ports)
				{
					if (P.Dir == Dir && P.CellOffset == FIntVector(0, 0, 0) && P.bInput == bIn && P.bOutput == bOut) bFound = true;
				}
				if (!bFound) return false;
			}
			return true;
		};
		const FIntVector PX52(1, 0, 0), MX52(-1, 0, 0), PY52(0, 1, 0), MY52(0, -1, 0), PZ52(0, 0, 1);
		const FExoBlockDef* Sheath52 = ExoBlocks::Find(FName(TEXT("iron_sheathing")));
		const FExoBlockDef* Frame52 = ExoBlocks::Find(FName(TEXT("iron_frame")));
		const bool bNewDefs52 =
			Sheath52 && Sheath52->Family == EExoBlockFamily::Block && Sheath52->Category == EExoBlockCategory::Construction && Sheath52->IconId == FName(TEXT("block_iron"))
			&& Sheath52->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_iron_sheathing.SM_Con_iron_sheathing") && Sheath52->NameRu == TEXT("Блок железной обшивки") && Sheath52->NameEn == TEXT("Iron Sheathing Block")
			&& Frame52 && Frame52->Family == EExoBlockFamily::Frame && Frame52->Category == EExoBlockCategory::Construction && Frame52->IconId == FName(TEXT("frame_iron"))
			&& Frame52->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_iron_frame.SM_Con_iron_frame") && Frame52->NameRu == TEXT("Блок железного каркаса") && Frame52->NameEn == TEXT("Iron Frame Block")
			&& HasPorts52(TEXT("conveyor"), { PX52, MX52 }, true, true)
			&& HasPorts52(TEXT("pipe_corner"), { PX52, PY52 }, true, true)
			&& HasPorts52(TEXT("pipe_t"), { MX52, PX52, PY52 }, true, true)
			&& HasPorts52(TEXT("pipe_x"), { MX52, PX52, MY52, PY52 }, true, true)
			&& HasPorts52(TEXT("pipe_corner_t"), { PX52, PY52, PZ52 }, true, true);
		Check(bNewDefs52, TEXT("Stage 5.2 data: iron blocks — iron_sheathing (Block, block_iron, Construction), iron_frame (Frame, frame_iron, Construction); conveyor ±X; pipe_corner +X/+Y, pipe_t -X/+X/+Y, pipe_x 4-way, pipe_corner_t +X/+Y/+Z (bidirectional, All filter)"));

		// ---- Stage 5.3: build-menu role categories — every one of the 33 defs maps to the expected category
		struct FBlockCatSpec { const TCHAR* Id; EExoBlockCategory Cat; };
		const FBlockCatSpec BlockCats53[] = {
			// Construction (18): wood/stone 8 families + iron block/frame
			{ TEXT("wood_block"), EExoBlockCategory::Construction }, { TEXT("wood_wall"), EExoBlockCategory::Construction },
			{ TEXT("wood_floor"), EExoBlockCategory::Construction }, { TEXT("wood_ceiling"), EExoBlockCategory::Construction },
			{ TEXT("wood_corner"), EExoBlockCategory::Construction }, { TEXT("wood_stairs"), EExoBlockCategory::Construction },
			{ TEXT("wood_slope"), EExoBlockCategory::Construction }, { TEXT("wood_frame"), EExoBlockCategory::Construction },
			{ TEXT("stone_block"), EExoBlockCategory::Construction }, { TEXT("stone_wall"), EExoBlockCategory::Construction },
			{ TEXT("stone_floor"), EExoBlockCategory::Construction }, { TEXT("stone_ceiling"), EExoBlockCategory::Construction },
			{ TEXT("stone_corner"), EExoBlockCategory::Construction }, { TEXT("stone_stairs"), EExoBlockCategory::Construction },
			{ TEXT("stone_slope"), EExoBlockCategory::Construction }, { TEXT("stone_frame"), EExoBlockCategory::Construction },
			{ TEXT("iron_sheathing"), EExoBlockCategory::Construction }, { TEXT("iron_frame"), EExoBlockCategory::Construction },
			// Stage 5.8 glass: glass_block + glass_wall (Construction)
			{ TEXT("glass_block"), EExoBlockCategory::Construction }, { TEXT("glass_wall"), EExoBlockCategory::Construction },
			// Stage 6.0: plates, doors, garage door, window (Construction) + mech devices (Control)
			{ TEXT("plate_wood"), EExoBlockCategory::Construction }, { TEXT("plate_stone"), EExoBlockCategory::Construction },
			{ TEXT("plate_metal"), EExoBlockCategory::Construction }, { TEXT("door_wood"), EExoBlockCategory::Construction },
			{ TEXT("door_metal"), EExoBlockCategory::Construction }, { TEXT("garage_door"), EExoBlockCategory::Construction },
			{ TEXT("glass_window"), EExoBlockCategory::Construction },
			{ TEXT("mech_rotor"), EExoBlockCategory::Control }, { TEXT("mech_piston"), EExoBlockCategory::Control },
			{ TEXT("mech_hinge"), EExoBlockCategory::Control },
			// Storage (6): container, conveyor, 4 connecting pipes
			{ TEXT("conveyor"), EExoBlockCategory::Storage }, { TEXT("container"), EExoBlockCategory::Storage },
			{ TEXT("pipe_corner"), EExoBlockCategory::Storage }, { TEXT("pipe_t"), EExoBlockCategory::Storage },
			{ TEXT("pipe_x"), EExoBlockCategory::Storage }, { TEXT("pipe_corner_t"), EExoBlockCategory::Storage },
			// Production (3)
			{ TEXT("refiner"), EExoBlockCategory::Production }, { TEXT("assembler"), EExoBlockCategory::Production },
			{ TEXT("assembler_advanced"), EExoBlockCategory::Production },
			// Energy (6): solar, batteries, wind turbine + Stage 5.8 light blocks (lamp, spotlight)
			{ TEXT("solar_panel"), EExoBlockCategory::Energy }, { TEXT("battery_large"), EExoBlockCategory::Energy },
			{ TEXT("battery_small"), EExoBlockCategory::Energy }, { TEXT("wind_turbine_small"), EExoBlockCategory::Energy },
			{ TEXT("lamp"), EExoBlockCategory::Energy }, { TEXT("spotlight"), EExoBlockCategory::Energy },
			// Stage 5.8 hydro generator (Energy, big grid only)
			{ TEXT("hydro_generator"), EExoBlockCategory::Energy },
			// Control (2): base panel + pilot seat (Stage 5.4)
			{ TEXT("base_panel"), EExoBlockCategory::Control }, { TEXT("pilot_seat"), EExoBlockCategory::Control },
			// Movement (6): wheels 1x1/3x3/5x5 + tracks 1x5/2x9/3x16 (Stage 5.6)
			{ TEXT("wheel_1x1"), EExoBlockCategory::Movement }, { TEXT("wheel_3x3"), EExoBlockCategory::Movement },
			{ TEXT("wheel_5x5"), EExoBlockCategory::Movement }, { TEXT("track_1x5"), EExoBlockCategory::Movement },
			{ TEXT("track_2x9"), EExoBlockCategory::Movement }, { TEXT("track_3x16"), EExoBlockCategory::Movement },
		};
		int32 BadCat53 = 0;
		int32 CatCount53[6] = { 0, 0, 0, 0, 0, 0 };
		for (const FBlockCatSpec& S : BlockCats53)
		{
			const FExoBlockDef* D = ExoBlocks::Find(FName(S.Id));
			if (!D || D->Category != S.Cat)
			{
				++BadCat53;
			}
			else
			{
				++CatCount53[static_cast<int32>(D->Category)];
			}
		}
		Check(BadCat53 == 0 && ExoBlocks::All().Num() == 54 && static_cast<int32>(UE_ARRAY_COUNT(BlockCats53)) == 54
			&& CatCount53[0] == 27 && CatCount53[1] == 6 && CatCount53[2] == 3 && CatCount53[3] == 7 && CatCount53[4] == 5 && CatCount53[5] == 6,
			FString::Printf(TEXT("Stage 5.3/5.6/5.8/6.0 categories: all 54 block defs map to the role table — Construction 27 (wood/stone 16 + iron_sheathing + iron_frame + glass_block + glass_wall + 3 plates + door_wood + door_metal + garage_door + glass_window), Storage 6 (container, conveyor, 4 pipes), Production 3 (refiner, assembler, assembler_advanced), Energy 7 (solar_panel, battery_large, battery_small, wind_turbine_small, lamp, spotlight, hydro_generator), Control 5 (base_panel, pilot_seat, mech_rotor, mech_piston, mech_hinge), Movement 6 (wheel_1x1/3x3/5x5, track_1x5/2x9/3x16) (%d bad)"), BadCat53));

		// ---- Stage 5.4: pilot_seat definition + physical mass/buoyancy data for all 33 blocks
		{
			const FExoBlockDef* Seat54 = ExoBlocks::Find(FName(TEXT("pilot_seat")));
			const bool bSeatDef54 = Seat54 && Seat54->Family == EExoBlockFamily::PilotSeat && Seat54->Category == EExoBlockCategory::Control
				&& Seat54->NameRu == TEXT("Кресло пилота") && Seat54->NameEn == TEXT("Pilot Seat")
				&& !Seat54->DescRu.IsEmpty() && !Seat54->DescEn.IsEmpty()
				&& Seat54->SizeCellsBig == FIntVector(1, 1, 1) && Seat54->SizeCellsSmall == FIntVector(4, 4, 4)
				&& Seat54->bFunctional && Seat54->bConductive && !Seat54->bStoresItems && !Seat54->bIsPipe
				&& !Seat54->bGeneratesPower && !Seat54->bConsumesPower && !Seat54->bStoresPower
				&& Seat54->PowerUseW == 0.0f && Seat54->InputSlots == 0 && Seat54->OutputSlots == 0 && Seat54->Ports.Num() == 0
				&& Seat54->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_pilot_seat.SM_Con_pilot_seat")
				&& Seat54->IconId == FName(TEXT("block_pilot_seat"))
				&& FMath::IsNearlyEqual(Seat54->MassKg, 85.0f, 0.01f) && FMath::IsNearlyEqual(Seat54->BuoyancyVolumeCm3, 1000000.0f, 1.0f)
				&& CostIs52(TEXT("pilot_seat"), 0, { {TEXT("steel_plate"), 2}, {TEXT("circuit"), 1}, {TEXT("motor"), 1}, {TEXT("metal_grid"), 1}, {TEXT("fasteners"), 2} })
				&& CostIs52(TEXT("pilot_seat"), 1, { {TEXT("steel_plate"), 1}, {TEXT("circuit"), 1}, {TEXT("motor"), 1}, {TEXT("fasteners"), 1} });
			Check(bSeatDef54, TEXT("Stage 5.4 data: pilot_seat — PilotSeat / Control, «Кресло пилота» / Pilot Seat, 1x1x1 / 4x4x4, functional conductive no storage/ports 0 W, mesh SM_Con_pilot_seat, icon block_pilot_seat, costs Big steel_plate x2+circuit+motor+metal_grid+fasteners x2 / Small steel_plate+circuit+motor+fasteners, 85 kg / 1,000,000 cm3"));

			int32 BadPhys54 = 0;
			for (const FExoBlockDef& D : ExoBlocks::All())
			{
				if (!(D.MassKg > 0.0f) || !(D.BuoyancyVolumeCm3 > 0.0f))
				{
					++BadPhys54;
				}
			}
			const FExoBlockDef* WoodB54 = ExoBlocks::Find(FName(TEXT("wood_block")));
			const FExoBlockDef* StoneB54 = ExoBlocks::Find(FName(TEXT("stone_block")));
			const FExoBlockDef* BatSmall54 = ExoBlocks::Find(FName(TEXT("battery_small")));
			const FExoBlockDef* Solar54 = ExoBlocks::Find(FName(TEXT("solar_panel")));
			const FExoBlockDef* Conv54 = ExoBlocks::Find(FName(TEXT("conveyor")));
			const FExoBlockDef* Wind54 = ExoBlocks::Find(FName(TEXT("wind_turbine_small")));
			const FExoBlockDef* FrameIron54 = ExoBlocks::Find(FName(TEXT("iron_frame")));
			const FExoBlockDef* Hydro54 = ExoBlocks::Find(FName(TEXT("hydro_generator")));
			const bool bPhysOk54 = BadPhys54 == 0 && ExoBlocks::All().Num() >= 44
				&& Hydro54 && FMath::IsNearlyEqual(Hydro54->MassKg, 3200.0f, 0.01f) && FMath::IsNearlyEqual(Hydro54->BuoyancyVolumeCm3, 2400000.0f, 1.0f)
				&& Hydro54->MassKg * 1000.0f > Hydro54->BuoyancyVolumeCm3
				&& Hydro54->bBigGridOnly && !ExoBlocks::IsAllowedOnGrid(*Hydro54, 1) && ExoBlocks::IsAllowedOnGrid(*Hydro54, 0)
				&& Hydro54->Family == EExoBlockFamily::HydroTurbine && Hydro54->PowerPeakW == 3000.0f && Hydro54->SizeCellsBig == FIntVector(5, 3, 3)
				&& Hydro54->IconId == FName(TEXT("block_hydro"))
				&& CostIs52(TEXT("hydro_generator"), 0, { {TEXT("steel_plate"), 6}, {TEXT("motor"), 2}, {TEXT("metal_grid"), 4}, {TEXT("wire"), 4}, {TEXT("circuit"), 2}, {TEXT("fasteners"), 8} })
				&& Hydro54->CostSmall.Num() == 0
				&& WoodB54 && StoneB54 && WoodB54->MassKg * 1000.0f < WoodB54->BuoyancyVolumeCm3 && StoneB54->MassKg * 1000.0f > StoneB54->BuoyancyVolumeCm3
				&& BatSmall54 && FMath::IsNearlyEqual(BatSmall54->MassKg, 22.0f, 0.01f) && FMath::IsNearlyEqual(BatSmall54->BuoyancyVolumeCm3, 31250.0f, 1.0f)
				&& Solar54 && FMath::IsNearlyEqual(Solar54->MassKg, 45.0f, 0.01f) && FMath::IsNearlyEqual(Solar54->BuoyancyVolumeCm3, 500000.0f, 1.0f)
				&& Conv54 && FMath::IsNearlyEqual(Conv54->MassKg, 26.0f, 0.01f) && FMath::IsNearlyEqual(Conv54->BuoyancyVolumeCm3, 38000.0f, 1.0f)
				&& Wind54 && FMath::IsNearlyEqual(Wind54->MassKg, 170.0f, 0.01f) && FMath::IsNearlyEqual(Wind54->BuoyancyVolumeCm3, 2000000.0f, 1.0f)
				&& FrameIron54 && FrameIron54->MassKg * 1000.0f < FrameIron54->BuoyancyVolumeCm3;
			Check(bPhysOk54, FString::Printf(TEXT("Stage 5.4/5.6/5.8 data: all 41 defs have MassKg > 0 and BuoyancyVolumeCm3 > 0 (%d bad); wood_block %.0f kg / %.0f cm3 floats (~18%% submerged), stone_block %.0f kg / %.0f cm3 sinks; battery_small 22 kg / 31,250 cm3, solar_panel 45 kg / 500,000 cm3, conveyor 26 kg / 38,000 cm3, wind_turbine_small 170 kg / 2,000,000 cm3, iron_frame 160 kg / 500,000 cm3 buoyant"),
				BadPhys54, WoodB54 ? WoodB54->MassKg : 0.0f, WoodB54 ? WoodB54->BuoyancyVolumeCm3 : 0.0f, StoneB54 ? StoneB54->MassKg : 0.0f, StoneB54 ? StoneB54->BuoyancyVolumeCm3 : 0.0f));
		}
		const bool bCatLabels53 =
			ExoBlocks::CategoryLabel(EExoBlockCategory::Construction) == ExoLoc::Tr(TEXT("Строительные блоки"), TEXT("Construction blocks"))
			&& ExoBlocks::CategoryLabel(EExoBlockCategory::Storage) == ExoLoc::Tr(TEXT("Хранение"), TEXT("Storage"))
			&& ExoBlocks::CategoryLabel(EExoBlockCategory::Production) == ExoLoc::Tr(TEXT("Производство"), TEXT("Production"))
			&& ExoBlocks::CategoryLabel(EExoBlockCategory::Energy) == ExoLoc::Tr(TEXT("Энергия"), TEXT("Energy"))
			&& ExoBlocks::CategoryLabel(EExoBlockCategory::Control) == ExoLoc::Tr(TEXT("Управление"), TEXT("Control"))
			&& ExoBlocks::CategoryLabel(EExoBlockCategory::Movement) == ExoLoc::Tr(TEXT("Движение"), TEXT("Movement"));
		Check(bCatLabels53, TEXT("Stage 5.3/5.6 categories: CategoryLabel — Строительные блоки / Construction blocks, Хранение / Storage, Производство / Production, Энергия / Energy, Управление / Control, Движение / Movement"));

		// ---- Stage 5.6: vehicle blocks (wheels 1x1/3x3/5x5, tracks 1x5/2x9/3x16), grid-independent physical size
		{
			struct FVehSpec { const TCHAR* Id; EExoBlockFamily Fam; FIntVector Big; FIntVector Small; int32 Size; int32 Width; const TCHAR* WheelMesh; const TCHAR* MountMesh; };
			const FVehSpec Specs[] = {
				{ TEXT("wheel_1x1"), EExoBlockFamily::Wheel, FIntVector(1, 1, 1), FIntVector(4, 4, 4), 1, 1, TEXT("SM_Con_wheel_1"), TEXT("SM_Con_wheelsusp_1") },
				{ TEXT("wheel_3x3"), EExoBlockFamily::Wheel, FIntVector(3, 3, 3), FIntVector(12, 12, 12), 3, 1, TEXT("SM_Con_wheel_3"), TEXT("SM_Con_wheelsusp_3") },
				{ TEXT("wheel_5x5"), EExoBlockFamily::Wheel, FIntVector(5, 5, 5), FIntVector(20, 20, 20), 5, 1, TEXT("SM_Con_wheel_5"), TEXT("SM_Con_wheelsusp_5") },
				{ TEXT("track_1x5"), EExoBlockFamily::Track, FIntVector(5, 1, 1), FIntVector(20, 4, 4), 5, 1, TEXT("SM_Con_track_1x5"), TEXT("SM_Con_trackframe_1x5") },
				{ TEXT("track_2x9"), EExoBlockFamily::Track, FIntVector(9, 2, 1), FIntVector(36, 8, 4), 9, 2, TEXT("SM_Con_track_2x9"), TEXT("SM_Con_trackframe_2x9") },
				{ TEXT("track_3x16"), EExoBlockFamily::Track, FIntVector(16, 3, 1), FIntVector(64, 12, 4), 16, 3, TEXT("SM_Con_track_3x16"), TEXT("SM_Con_trackframe_3x16") },
			};
			int32 BadVeh56 = 0;
			for (const FVehSpec& Spec : Specs)
			{
				const FExoBlockDef* D = ExoBlocks::Find(FName(Spec.Id));
				const bool bOk = D && D->Family == Spec.Fam && D->Category == EExoBlockCategory::Movement
					&& D->VehiclePart == (Spec.Fam == EExoBlockFamily::Wheel ? EExoVehiclePart::Wheel : EExoVehiclePart::Track)
					&& D->SizeCellsBig == Spec.Big && D->SizeCellsSmall == Spec.Small
					&& D->VehicleSizeBlocks == Spec.Size && D->VehicleWidthBlocks == Spec.Width
					&& D->MeshCompletePath == FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), Spec.WheelMesh, Spec.WheelMesh)
					&& D->VehicleMountMeshPath == FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), Spec.MountMesh, Spec.MountMesh)
					&& D->IconId == FName(*FString::Printf(TEXT("block_%s"), Spec.Id))
					&& D->bFunctional && D->bConductive && !D->bStoresItems && D->Ports.Num() == 0 && D->InputSlots == 0 && D->OutputSlots == 0
					&& (Spec.Fam == EExoBlockFamily::Wheel ? (D->SizeCellsBig.X * 100 == Spec.Size * 100 && D->SizeCellsSmall.X * 25 == Spec.Size * 100) : (D->SizeCellsBig.X * 100 == Spec.Size * 100 && D->SizeCellsSmall.X * 25 == Spec.Size * 100))
					&& D->CostBig.Num() > 0 && D->CostSmall.Num() > 0 && D->MassKg > 0.0f && D->BuoyancyVolumeCm3 > 0.0f;
				if (!bOk)
				{
					++BadVeh56;
				}
			}
			Check(BadVeh56 == 0, FString::Printf(TEXT("Stage 5.6 data: 6 vehicle blocks (wheel_1x1/3x3/5x5 Wheel, track_1x5/2x9/3x16 Track) in Movement category, sizes Big/Small with identical physical size (1/3/5 m), vehicle part/size/width, wheel + mount meshes, icons, functional conductive 0 storage/ports, costs, mass/buoyancy (%d bad)"), BadVeh56));
		}

		const bool bCosts52 =
			CostIs52(TEXT("iron_sheathing"), 0, { {TEXT("steel_plate"), 2}, {TEXT("metal_grid"), 1}, {TEXT("fasteners"), 2} })
			&& CostIs52(TEXT("iron_sheathing"), 1, { {TEXT("steel_plate"), 1}, {TEXT("fasteners"), 2} })
			&& CostIs52(TEXT("iron_frame"), 0, { {TEXT("metal_pipe"), 2}, {TEXT("steel_plate"), 1}, {TEXT("fasteners"), 2} })
			&& CostIs52(TEXT("iron_frame"), 1, { {TEXT("metal_pipe"), 1}, {TEXT("fasteners"), 1} })
			&& CostIs52(TEXT("pipe_corner"), 0, { {TEXT("metal_pipe"), 1}, {TEXT("fasteners"), 1} }) && CostIs52(TEXT("pipe_corner"), 1, { {TEXT("metal_pipe"), 1} })
			&& CostIs52(TEXT("pipe_t"), 0, { {TEXT("metal_pipe"), 2}, {TEXT("fasteners"), 1} }) && CostIs52(TEXT("pipe_t"), 1, { {TEXT("metal_pipe"), 1}, {TEXT("fasteners"), 1} })
			&& CostIs52(TEXT("pipe_x"), 0, { {TEXT("metal_pipe"), 2}, {TEXT("fasteners"), 2} }) && CostIs52(TEXT("pipe_x"), 1, { {TEXT("metal_pipe"), 1}, {TEXT("fasteners"), 1} })
			&& CostIs52(TEXT("pipe_corner_t"), 0, { {TEXT("metal_pipe"), 2}, {TEXT("fasteners"), 1} }) && CostIs52(TEXT("pipe_corner_t"), 1, { {TEXT("metal_pipe"), 1}, {TEXT("fasteners"), 1} })
			&& CostIs52(TEXT("wind_turbine_small"), 0, { {TEXT("steel_plate"), 2}, {TEXT("motor"), 1}, {TEXT("metal_grid"), 2}, {TEXT("wire"), 1}, {TEXT("fasteners"), 2} })
			&& CostIs52(TEXT("wind_turbine_small"), 1, { {TEXT("steel_plate"), 1}, {TEXT("motor"), 1}, {TEXT("metal_grid"), 1}, {TEXT("fasteners"), 1} })
			&& CostIs52(TEXT("assembler_advanced"), 0, { {TEXT("steel_plate"), 3}, {TEXT("circuit"), 2}, {TEXT("motor"), 1}, {TEXT("servo_drive"), 1}, {TEXT("metal_grid"), 2}, {TEXT("energy_cell"), 1} })
			&& CostIs52(TEXT("assembler_advanced"), 1, { {TEXT("steel_plate"), 3}, {TEXT("circuit"), 2}, {TEXT("motor"), 1}, {TEXT("servo_drive"), 1}, {TEXT("metal_grid"), 1} })
			&& CostIs52(TEXT("base_panel"), 0, { {TEXT("circuit"), 2}, {TEXT("steel_plate"), 2}, {TEXT("metal_grid"), 1}, {TEXT("wire"), 2} })
			&& CostIs52(TEXT("base_panel"), 1, { {TEXT("circuit"), 1}, {TEXT("steel_plate"), 1}, {TEXT("metal_grid"), 1}, {TEXT("wire"), 1} });
		Check(bCosts52, TEXT("Stage 5.2 data: all 9 new block cost tables exact for Big and Small grids (iron sheathing/frame, 4 pipes, wind turbine, advanced assembler, base panel)"));

		const bool bAdvDef52 = BlkAdv52 && BlkAdv52->Family == EExoBlockFamily::AssemblerAdvanced && BlkAdv52->Category == EExoBlockCategory::Production
			&& BlkAdv52->SizeCellsBig == FIntVector(2, 1, 1) && BlkAdv52->SizeCellsSmall == FIntVector(8, 4, 4)
			&& BlkAdv52->bFunctional && BlkAdv52->bConductive && BlkAdv52->bStoresItems && BlkAdv52->bConsumesPower
			&& BlkAdv52->PowerUseW == 120.0f && BlkAdv52->InputSlots == 12 && BlkAdv52->OutputSlots == 6
			&& BlkAdv52->IconId == FName(TEXT("block_assembler_advanced"))
			&& BlkAdv52->MeshCompletePath == TEXT("/Game/Construction/Meshes/SM_Con_assembler_advanced.SM_Con_assembler_advanced")
			&& BlkAdv52->Ports.Num() == 4;
		bool bAdvPorts52 = false;
		if (BlkAdv52)
		{
			bool bIn0 = false, bIn1 = false, bOutBig = false, bOutSmall = false;
			for (const FExoPortDef& P : BlkAdv52->Ports)
			{
				if (P.Dir == FIntVector(-1, 0, 0) && P.bInput && !P.bOutput && P.CellOffset == FIntVector(0, 0, 0)) bIn0 = true;
				if (P.Dir == FIntVector(-1, 0, 0) && P.bInput && !P.bOutput && P.CellOffset == FIntVector(1, 0, 0)) bIn1 = true;
				if (P.Dir == FIntVector(1, 0, 0) && P.bOutput && !P.bInput && P.CellOffset == FIntVector(1, 0, 0)) bOutBig = true;
				if (P.Dir == FIntVector(1, 0, 0) && P.bOutput && !P.bInput && P.CellOffset == FIntVector(7, 0, 0)) bOutSmall = true;
			}
			bAdvPorts52 = bIn0 && bIn1 && bOutBig && bOutSmall;
		}
		Check(bAdvDef52 && bAdvPorts52, TEXT("Stage 5.2 data: assembler_advanced — AssemblerAdvanced, 2x1x1 / 8x4x4, 120 W, 12 in / 6 out, input -X cells x=0,1, output +X x=1 (Big) / x=7 (Small)"));

		const FExoBlockDef* WindDef52 = ExoBlocks::Find(FName(TEXT("wind_turbine_small")));
		const bool bWindDef52 = WindDef52 && WindDef52->Family == EExoBlockFamily::WindTurbine && WindDef52->Category == EExoBlockCategory::Energy
			&& WindDef52->SizeCellsBig == FIntVector(1, 1, 2) && WindDef52->SizeCellsSmall == FIntVector(4, 4, 8)
			&& WindDef52->bFunctional && WindDef52->bConductive && WindDef52->bGeneratesPower && !WindDef52->bConsumesPower && WindDef52->PowerPeakW == 450.0f
			&& WindDef52->RotorMeshPath == TEXT("/Game/Construction/Meshes/SM_Con_wind_turbine_rotor.SM_Con_wind_turbine_rotor")
			&& WindDef52->RotorOffsetCm.Equals(FVector(85.0, 50.0, 185.0), 0.001)
			&& WindDef52->RotorAxis.Equals(FVector(1.0, 0.0, 0.0), 0.001) && FMath::IsNearlyEqual(WindDef52->RotorMaxRadPerSec, 9.0f, 0.001f)
			&& WindDef52->IconId == FName(TEXT("block_turbine")) && WindDef52->NameRu == TEXT("Ветрогенератор малый");
		Check(bWindDef52, TEXT("Stage 5.2 data: wind_turbine_small — WindTurbine, 1x1x2 / 4x4x8, 450 W peak, rotor SM_Con_wind_turbine_rotor, offset (85,50,185), axis (1,0,0), max 9 rad/s, icon block_turbine"));

		const FExoBlockDef* Panel52 = ExoBlocks::Find(FName(TEXT("base_panel")));
		const bool bPanel52 = Panel52 && Panel52->Family == EExoBlockFamily::BasePanel && Panel52->Category == EExoBlockCategory::Control
			&& Panel52->SizeCellsBig == FIntVector(1, 1, 1) && Panel52->SizeCellsSmall == FIntVector(4, 4, 4)
			&& Panel52->bFunctional && Panel52->bConductive && !Panel52->bStoresItems && Panel52->PowerUseW == 0.0f
			&& Panel52->IconId == FName(TEXT("block_base_panel")) && Panel52->NameRu == TEXT("Панель управления базой") && Panel52->NameEn == TEXT("Base Control Panel");
		Check(bPanel52, TEXT("Stage 5.2 data: base_panel — BasePanel, 1x1x1 / 4x4x4, functional, conductive, no storage, 0 W, icon block_base_panel"));

		// ---- wind formula direct checks (curve, height, combined output)
		// Stage 5.8 POWER-GEN wind model: cubic curve (cut-in 2.5, rated 10.5, cut-out 25) + power-law shear (h/10 m)^0.143.
		const float Curve6 = ExoPower::WindCurve(6.0f);
		const float Shear2m = ExoPower::WindHeightFactor(200.0f);
		const bool bWindMath52 = ExoPower::WindCurve(2.5f) == 0.0f && ExoPower::WindCurve(2.4f) == 0.0f
			&& FMath::IsNearlyEqual(ExoPower::WindCurve(10.5f), 1.0f, 0.0001f) && FMath::IsNearlyEqual(ExoPower::WindCurve(11.0f), 1.0f, 0.0001f)
			&& ExoPower::WindCurve(24.0f) > 0.0f && ExoPower::WindCurve(24.0f) < 0.5f && ExoPower::WindCurve(25.0f) == 0.0f && ExoPower::WindCurve(26.0f) == 0.0f
			&& FMath::IsNearlyEqual(Curve6, FMath::Pow((6.0f - 2.5f) / 8.0f, 3.0f), 0.0001f)
			&& FMath::IsNearlyEqual(ExoPower::WindHeightFactor(1000.0f), 1.0f, 0.0001f)
			&& FMath::IsNearlyEqual(Shear2m, FMath::Pow(0.2f, 0.143f), 0.0002f)
			&& FMath::IsNearlyEqual(ExoPower::WindHeightFactor(4200.0f), FMath::Pow(4.2f, 0.143f), 0.0002f)
			&& FMath::IsNearlyEqual(ExoPower::WindHeightFactor(-3000.0f), 0.55f, 0.0001f);
		// At a 2 m hub the 10 m reference wind 11 m/s shears to 8.73 m/s; rated 441 W needs 13.85 m/s at 10 m.
		const float Curve11At2m = ExoPower::WindCurve(11.0f * Shear2m);
		const float Rated2m = ExoPower::WindCurve(11.0f / Shear2m);
		const bool bWindOut52 = WindDef52
			&& FMath::IsNearlyEqual(ExoPower::WindTurbineOutputW(*WindDef52, 200.0f, 11.0f / Shear2m, true), 450.0f * 0.98f, 0.05f)
			&& FMath::IsNearlyEqual(ExoPower::WindTurbineOutputW(*WindDef52, 200.0f, 11.0f, true), 450.0f * Curve11At2m * 0.98f, 0.02f)
			&& FMath::IsNearlyEqual(ExoPower::WindTurbineOutputW(*WindDef52, 1000.0f, 11.0f, true), 450.0f * 0.98f, 0.05f)
			&& FMath::IsNearlyEqual(Rated2m, 1.0f, 0.0001f)
			&& ExoPower::WindTurbineOutputW(*WindDef52, 200.0f, 11.0f, false) == 0.0f
			&& ExoPower::WindTurbineOutputW(*WindDef52, 200.0f, 2.0f, true) == 0.0f
			&& ExoPower::WindTurbineOutputW(*WindDef52, 200.0f, 40.0f, true) == 0.0f;
		Check(bWindMath52 && bWindOut52, TEXT("Stage 5.8 data: wind formula — cubic curve ((V-2.5)/8.0)^3, cut-in 2.5, rated 10.5, smooth cut-out 22..25; shear (h/10 m)^0.143 clamped 0.55..1.50 (2 m -> 0.794, 10 m -> 1.0, 42 m -> 1.226); output = 450 * curve(v_ref * shear) * 0.98 (441 W net at rated hub wind), disabled/below-cut-in/cut-out -> 0"));

		// ---- rotated ports end-to-end: corner pipe rotated 90° routes refiner output into the rotated +Y container
		{
			FExoStructure RotS;
			RotS.GridKind = 0;
			auto AddRotBlock = [&RotS](const TCHAR* Id, FIntVector Cell, const FQuat& Rot) -> int32
			{
				const FExoBlockDef* D = ExoBlocks::Find(FName(Id));
				FExoBlockInstance B;
				B.Index = RotS.Blocks.Num();
				B.DefId = FName(Id);
				B.Cell = Cell;
				B.LocalRot = Rot;
				B.Progress = 100;
				B.bEnabled = true;
				if (D)
				{
					const FIntVector Size = ExoBlocks::SizeCellsFor(*D, RotS.GridKind);
					B.InputItems.SetNum(FMath::Max(0, D->InputSlots));
					B.OutputItems.SetNum(FMath::Max(0, D->OutputSlots));
					for (int32 X = 0; X < Size.X; ++X)
					{
						for (int32 Y = 0; Y < Size.Y; ++Y)
						{
							for (int32 Z = 0; Z < Size.Z; ++Z)
							{
								RotS.CellToBlock.Add(Cell + FIntVector(X, Y, Z), B.Index);
							}
						}
					}
				}
				RotS.Blocks.Add(B);
				return B.Index;
			};
			const FQuat Yaw90 = FRotator(0.0f, 90.0f, 0.0f).Quaternion();
			const int32 RRef = AddRotBlock(TEXT("refiner"), FIntVector(-2, 0, 0), FQuat::Identity);
			const int32 RCorner = AddRotBlock(TEXT("pipe_corner"), FIntVector(0, 0, 0), Yaw90);
			const int32 RCUp = AddRotBlock(TEXT("container"), FIntVector(0, 1, 0), FQuat::Identity);
			const int32 RCWrong = AddRotBlock(TEXT("container"), FIntVector(1, 0, 0), FQuat::Identity);
			RotS.Blocks[RRef].OutputItems[0].ItemId = FName(TEXT("iron_ingot"));
			RotS.Blocks[RRef].OutputItems[0].Count = 2;
			const bool bRotConn = ExoItemNetwork::AreBlocksConnected(RotS, RRef, RCorner) && ExoItemNetwork::AreBlocksConnected(RotS, RCorner, RCUp)
				&& !ExoItemNetwork::AreBlocksConnected(RotS, RCorner, RCWrong);
			for (int32 t = 0; t < 4; ++t)
			{
				ExoItemNetwork::TickStructure(RotS, 0.1f);
			}
			int32 Landed = 0;
			for (const FExoItemStack& St : RotS.Blocks[RCUp].InputItems)
			{
				if (St.ItemId == FName(TEXT("iron_ingot")))
				{
					Landed += St.Count;
				}
			}
			Check(bRotConn && Landed == 2, TEXT("Stage 5.2 data: rotation-aware ports — corner pipe rotated 90° about Z connects refiner -> pipe (+Y/-X faces) -> container at +Y and transfers 2 ingots; old +X neighbour stays disconnected"));

			// rotated 2x1x1 refiner: input on +X, output on -X
			FExoStructure RotR;
			RotR.GridKind = 0;
			auto AddRotBlock2 = [&RotR](const TCHAR* Id, FIntVector Cell, const FQuat& Rot) -> int32
			{
				const FExoBlockDef* D = ExoBlocks::Find(FName(Id));
				FExoBlockInstance B;
				B.Index = RotR.Blocks.Num();
				B.DefId = FName(Id);
				B.Cell = Cell;
				B.LocalRot = Rot;
				B.Progress = 100;
				B.bEnabled = true;
				if (D)
				{
					const FIntVector Size = ExoBlocks::SizeCellsFor(*D, RotR.GridKind);
					B.InputItems.SetNum(FMath::Max(0, D->InputSlots));
					B.OutputItems.SetNum(FMath::Max(0, D->OutputSlots));
					for (int32 X = 0; X < Size.X; ++X)
					{
						for (int32 Y = 0; Y < Size.Y; ++Y)
						{
							for (int32 Z = 0; Z < Size.Z; ++Z)
							{
								RotR.CellToBlock.Add(Cell + FIntVector(X, Y, Z), B.Index);
							}
						}
					}
				}
				RotR.Blocks.Add(B);
				return B.Index;
			};
			const FQuat Yaw180 = FRotator(0.0f, 180.0f, 0.0f).Quaternion();
			const int32 RIn = AddRotBlock2(TEXT("container"), FIntVector(2, 0, 0), FQuat::Identity);
			const int32 RMid = AddRotBlock2(TEXT("refiner"), FIntVector(0, 0, 0), Yaw180);
			const int32 ROut = AddRotBlock2(TEXT("container"), FIntVector(-1, 0, 0), FQuat::Identity);
			RotR.Blocks[RIn].InputItems[0].ItemId = FName(TEXT("iron_ore"));
			RotR.Blocks[RIn].InputItems[0].Count = 4;
			RotR.Blocks[RMid].OutputItems[0].ItemId = FName(TEXT("iron_ingot"));
			RotR.Blocks[RMid].OutputItems[0].Count = 2;
			const bool bRotRConn = ExoItemNetwork::AreBlocksConnected(RotR, RIn, RMid) && ExoItemNetwork::AreBlocksConnected(RotR, RMid, ROut);
			for (int32 t = 0; t < 6; ++t)
			{
				ExoItemNetwork::TickStructure(RotR, 0.1f);
			}
			int32 OreIn = 0, IngotOut = 0;
			for (const FExoItemStack& St : RotR.Blocks[RMid].InputItems) { if (St.ItemId == FName(TEXT("iron_ore"))) OreIn += St.Count; }
			for (const FExoItemStack& St : RotR.Blocks[ROut].InputItems) { if (St.ItemId == FName(TEXT("iron_ingot"))) IngotOut += St.Count; }
			Check(bRotRConn && OreIn == 4 && IngotOut == 2, TEXT("Stage 5.2 data: rotation-aware non-cubic ports — refiner rotated 180° accepts ore on +X and outputs ingots on -X (2x1x1 footprint clamped to rotated faces)"));
		}
	}

	// ================================================================ Stage 5.1: loose rocks (Agent ROCKS)
	// Appended at the very end of the self-test (after the Stage 5 blocks above); pure helpers, no UWorld needed.
	{
		using namespace ExoLooseRocks;

		// ---- hashing, rock ids, pick yield, chunk mapping
		const uint64 RkH1 = Hash(20261227u, -3, 7, 42, 99u);
		const uint64 RkH2 = Hash(20261227u, -3, 7, 42, 99u);
		const uint64 RkH3 = Hash(20261227u, -3, 7, 43, 99u);
		const uint64 RkH4 = Hash(20261228u, -3, 7, 42, 99u);
		Check(RkH1 == RkH2 && RkH1 != RkH3 && RkH1 != RkH4, TEXT("Stage 5.1 rocks: hash(seed, chunk, index, salt) is deterministic and sensitive to seed / index"));

		bool RkIdsOk = true;
		for (int32 I = -50; I <= 50; ++I)
		{
			RkIdsOk &= MakeRockId(Hash(20261227u, 3, -9, I, 777u)) > 0;
		}
		Check(RkIdsOk && MakeRockId(0ull) == 1 && MakeRockId(0x80000000ull) == 1 && MakeRockId(0x7FFFFFFFull) == 0x7FFFFFFF,
			TEXT("Stage 5.1 rocks: MakeRockId masks to a positive int32 and never returns 0"));

		bool RkYieldOk = true;
		for (int32 Id = 1; Id <= 32; ++Id)
		{
			const int32 RkN = PickAmountFor(Id);
			RkYieldOk &= (RkN == 1 + (Id & 1)) && (RkN == 1 || RkN == 2);
		}
		Check(RkYieldOk && PickAmountFor(2) == 1 && PickAmountFor(3) == 2, TEXT("Stage 5.1 rocks: pick yield is deterministic 1 + (Id & 1) stone (1 or 2)"));

		Check(WorldToChunk(FVector(0.0, 0.0, 0.0)) == FIntPoint(0, 0) && WorldToChunk(FVector(-1.0, 3200.0, 0.0)) == FIntPoint(-1, 1) && WorldToChunk(FVector(3199.9, 3200.5, 0.0)) == FIntPoint(0, 1),
			TEXT("Stage 5.1 rocks: WorldToChunk uses floor division (negative coordinates map to the chunk below zero)"));

		// ---- flat synthetic world: deterministic scatter, 1..3 rocks per chunk, ids unique / in range, embed / size sanity
		auto RkFlatHeight = [](float, float) -> float { return 100.0f; };
		auto RkDryWorld = [](float, float) -> bool { return false; };
		TArray<FExoLooseRockGen> RkFlatA, RkFlatB, RkFlatOther;
		const FVector RkFlatSpawn(999999.0, 999999.0, 0.0); // far away: no spawn hero rocks in this chunk
		ScatterChunk(4242u, FIntPoint(5, -3), RkFlatSpawn, RkFlatHeight, RkDryWorld, RkFlatA);
		ScatterChunk(4242u, FIntPoint(5, -3), RkFlatSpawn, RkFlatHeight, RkDryWorld, RkFlatB);
		ScatterChunk(4243u, FIntPoint(5, -3), RkFlatSpawn, RkFlatHeight, RkDryWorld, RkFlatOther);
		bool RkSame = RkFlatA.Num() == RkFlatB.Num() && RkFlatA.Num() >= MinRocksPerChunk && RkFlatA.Num() <= MaxRocksPerChunk;
		bool RkOtherDiffers = RkFlatA.Num() != RkFlatOther.Num();
		for (int32 I = 0; I < RkFlatA.Num() && I < RkFlatB.Num(); ++I)
		{
			RkSame &= RkFlatA[I].Id == RkFlatB[I].Id && RkFlatA[I].LocationCm == RkFlatB[I].LocationCm && RkFlatA[I].Variant == RkFlatB[I].Variant
				&& RkFlatA[I].Scale == RkFlatB[I].Scale && RkFlatA[I].YawDeg == RkFlatB[I].YawDeg && RkFlatA[I].CenterCm == RkFlatB[I].CenterCm;
		}
		for (int32 I = 0; I < RkFlatA.Num() && I < RkFlatOther.Num(); ++I)
		{
			RkOtherDiffers |= RkFlatA[I].Id != RkFlatOther[I].Id || !RkFlatA[I].LocationCm.Equals(RkFlatOther[I].LocationCm, 0.01);
		}
		Check(RkSame && RkOtherDiffers, FString::Printf(TEXT("Stage 5.1 rocks: scatter is deterministic per seed/chunk (%d rocks, identical ids/positions/variants) and differs for another seed"), RkFlatA.Num()));

		bool RkRange = true;
		TSet<int32> RkFlatIds;
		for (const FExoLooseRockGen& RkR : RkFlatA)
		{
			RkRange &= RkR.Id > 0 && !RkFlatIds.Contains(RkR.Id);
			RkFlatIds.Add(RkR.Id);
			RkRange &= RkR.Variant < NumVariants && RkR.Scale >= ScaleMin - 1e-4f && RkR.Scale <= ScaleMax + 1e-4f;
			RkRange &= RkR.EmbedCm >= EmbedMinCm - 1e-4f && RkR.EmbedCm <= EmbedMaxCm + 1e-4f;
			RkRange &= RkR.YawDeg >= 0.0f && RkR.YawDeg < 360.0f;
			RkRange &= FMath::IsNearlyEqual(RkR.LocationCm.Z, static_cast<double>(100.0f - RkR.EmbedCm), 0.01);
			RkRange &= RkR.CenterCm.Z > RkR.LocationCm.Z;
			RkRange &= RkR.LocationCm.X >= 5.0 * ChunkSizeCm && RkR.LocationCm.X < 6.0 * ChunkSizeCm && RkR.LocationCm.Y >= -3.0 * ChunkSizeCm && RkR.LocationCm.Y < -2.0 * ChunkSizeCm;
			const FTransform Xf = MakeRockTransform(RkR);
			RkRange &= Xf.GetLocation().Equals(RkR.LocationCm, 0.001) && FMath::IsNearlyEqual(Xf.GetScale3D().X, static_cast<double>(RkR.Scale), 1e-4);
		}
		Check(RkRange, TEXT("Stage 5.1 rocks: rock ids nonzero/unique, variant 0..4, yaw 0..360, scale 0.8..1.3, embed 2..4 cm, inside chunk bounds, centre above base, transform matches"));

		// ---- rejection: all-water and steep-slope fields place nothing; gentle slope keeps rocks
		auto RkAllWater = [](float, float) -> bool { return true; };
		auto RkSteepHeight = [](float X, float) -> float { return 0.8f * X; };  // tan slope 0.8 >= 0.6
		auto RkGentleHeight = [](float X, float) -> float { return 0.2f * X; }; // tan slope 0.2 < 0.6
		TArray<FExoLooseRockGen> RkWaterOut, RkSteepOut, RkGentleOut;
		ScatterChunk(4242u, FIntPoint(5, -3), RkFlatSpawn, RkFlatHeight, RkAllWater, RkWaterOut);
		ScatterChunk(4242u, FIntPoint(5, -3), RkFlatSpawn, RkSteepHeight, RkDryWorld, RkSteepOut);
		ScatterChunk(4242u, FIntPoint(5, -3), RkFlatSpawn, RkGentleHeight, RkDryWorld, RkGentleOut);
		Check(RkWaterOut.Num() == 0 && RkSteepOut.Num() == 0 && RkGentleOut.Num() >= MinRocksPerChunk,
			TEXT("Stage 5.1 rocks: water cells and steep slopes (tan >= 0.6) are rejected; gentle slopes (tan 0.2) keep the rocks"));

		// ---- real world (generator + hydrology): 3x3 chunks around spawn, constraints, ids, guaranteed spawn hero rocks
		{
			const uint32 RkTestSeed = 20261227u;
			FExoWorldGenerator RkRockGen;
			RkRockGen.Initialize(RkTestSeed, 32, 100.0f);
			const FVector RkSpawn = RkRockGen.FindSpawnPointCm();
			const FIntPoint RkSpawnChunk = WorldToChunk(RkSpawn);
			auto RkHeightAt = [&RkRockGen](float X, float Y) -> float { return RkRockGen.GetHeightCm(X, Y); };
			auto RkIsWaterAt = [RkTestSeed](float X, float Y) -> bool { return ExoHydrology::SampleColumn(RkTestSeed, X, Y).Type != EExoWaterBody::None; };
			TArray<FExoLooseRockGen> RkRealRocks;
			TSet<int32> RkRealIds;
			bool RkNoWater = true, RkSlopeOk = true, RkTerrainOk = true, RkDimsOk = true;
			double RkMinSpawnDist = 1.0e9, RkMaxSpawnDist = 0.0;
			int32 RkSpawnRocks = 0, RkRegularRocks = 0;
			for (int32 Dy = -1; Dy <= 1; ++Dy)
			{
				for (int32 Dx = -1; Dx <= 1; ++Dx)
				{
					TArray<FExoLooseRockGen> RkChunkRocks;
					RkChunkRocks.Reserve(8);
					ScatterChunk(RkTestSeed, RkSpawnChunk + FIntPoint(Dx, Dy), RkSpawn, RkHeightAt, RkIsWaterAt, RkChunkRocks);
					for (const FExoLooseRockGen& RkR : RkChunkRocks)
					{
						RkNoWater &= !RkIsWaterAt(RkR.LocationCm.X, RkR.LocationCm.Y);
						RkNoWater &= !RkIsWaterAt(RkR.LocationCm.X + WaterProbeCm, RkR.LocationCm.Y) && !RkIsWaterAt(RkR.LocationCm.X - WaterProbeCm, RkR.LocationCm.Y)
							&& !RkIsWaterAt(RkR.LocationCm.X, RkR.LocationCm.Y + WaterProbeCm) && !RkIsWaterAt(RkR.LocationCm.X, RkR.LocationCm.Y - WaterProbeCm);
						RkSlopeOk &= IsSlopeGentle(RkR.GroundZ, RkHeightAt(RkR.LocationCm.X + SlopeProbeCm, RkR.LocationCm.Y), RkHeightAt(RkR.LocationCm.X - SlopeProbeCm, RkR.LocationCm.Y),
							RkHeightAt(RkR.LocationCm.X, RkR.LocationCm.Y + SlopeProbeCm), RkHeightAt(RkR.LocationCm.X, RkR.LocationCm.Y - SlopeProbeCm));
						RkTerrainOk &= FMath::IsNearlyEqual(RkR.LocationCm.Z, static_cast<double>(RkR.GroundZ - RkR.EmbedCm), 0.01) && FMath::IsFinite(RkR.GroundZ);
						RkDimsOk &= RkR.HeightCm >= 9.0f && RkR.HeightCm <= 18.0f && RkR.CenterCm.Z > RkR.GroundZ - RkR.EmbedCm;
						const double D = FVector2D::Distance(FVector2D(RkR.LocationCm.X, RkR.LocationCm.Y), FVector2D(RkSpawn.X, RkSpawn.Y));
						if (RkR.Source == 1)
						{
							++RkSpawnRocks;
							RkMinSpawnDist = FMath::Min(RkMinSpawnDist, D);
							RkMaxSpawnDist = FMath::Max(RkMaxSpawnDist, D);
						}
						else
						{
							++RkRegularRocks;
						}
						RkRealIds.Add(RkR.Id);
						RkRealRocks.Add(RkR);
					}
				}
			}
			Check(RkRealRocks.Num() == RkRealIds.Num() && RkRegularRocks >= 9 * MinRocksPerChunk && RkRegularRocks <= 9 * MaxRocksPerChunk,
				FString::Printf(TEXT("Stage 5.1 rocks: real-world sample around spawn has %d rocks in 9 chunks (%d regular, %d spawn hero), all ids unique"), RkRealRocks.Num(), RkRegularRocks, RkSpawnRocks));
			Check(RkNoWater, TEXT("Stage 5.1 rocks: no rock of the real-world sample sits in a hydrology water cell (centre + 4 shoreline probes at 140 cm)"));
			Check(RkSlopeOk && RkTerrainOk && RkDimsOk, TEXT("Stage 5.1 rocks: real-world rocks pass the slope limit (tan < 0.6), sit on terrain height minus 2..4 cm embed, and keep sane heights"));
			Check(RkSpawnRocks >= 2 && RkSpawnRocks <= NumSpawnRocks && RkMinSpawnDist >= 600.0 && RkMaxSpawnDist <= 1500.0,
				FString::Printf(TEXT("Stage 5.1 rocks: %d guaranteed spawn hero rocks within 6..15 m of spawn (actual %.1f..%.1f m) so pickable stones are visible immediately"), RkSpawnRocks, RkMinSpawnDist * 0.01, RkMaxSpawnDist * 0.01));

			// a different seed produces different rocks for the same chunk
			TArray<FExoLooseRockGen> RkSeedA, RkSeedB;
			ScatterChunk(RkTestSeed, RkSpawnChunk, RkSpawn, RkHeightAt, RkIsWaterAt, RkSeedA);
			ScatterChunk(RkTestSeed + 1u, RkSpawnChunk, RkSpawn, RkHeightAt, RkIsWaterAt, RkSeedB);
			bool RkSeedDiffers = RkSeedA.Num() != RkSeedB.Num();
			for (int32 I = 0; I < RkSeedA.Num() && I < RkSeedB.Num(); ++I)
			{
				RkSeedDiffers |= RkSeedA[I].Id != RkSeedB[I].Id || !RkSeedA[I].LocationCm.Equals(RkSeedB[I].LocationCm, 0.01);
			}
			Check(RkSeedDiffers, TEXT("Stage 5.1 rocks: a different world seed produces different rocks for the same chunk (ids / positions)"));

			// find a water-bearing chunk near spawn (8x8 hydrology probes) and verify its scattered rocks avoid water
			bool RkFoundWaterChunk = false;
			bool RkWaterChunkClean = true;
			int32 WaterChunkRocks = 0;
			FIntPoint RkWaterChunk(0, 0);
			for (int32 Ring = 1; Ring <= 14 && !RkFoundWaterChunk; ++Ring)
			{
				for (int32 Dy = -Ring; Dy <= Ring && !RkFoundWaterChunk; ++Dy)
				{
					for (int32 Dx = -Ring; Dx <= Ring && !RkFoundWaterChunk; ++Dx)
					{
						if (FMath::Max(FMath::Abs(Dx), FMath::Abs(Dy)) != Ring)
						{
							continue;
						}
						const FIntPoint C = RkSpawnChunk + FIntPoint(Dx, Dy);
						int32 RkWet = 0;
						for (int32 Sy = 0; Sy < 8; ++Sy)
						{
							for (int32 Sx = 0; Sx < 8; ++Sx)
							{
								const float X = (static_cast<float>(C.X) + (static_cast<float>(Sx) + 0.5f) / 8.0f) * ChunkSizeCm;
								const float Y = (static_cast<float>(C.Y) + (static_cast<float>(Sy) + 0.5f) / 8.0f) * ChunkSizeCm;
								RkWet += RkIsWaterAt(X, Y) ? 1 : 0;
							}
						}
						if (RkWet >= 4)
						{
							RkFoundWaterChunk = true;
							RkWaterChunk = C;
						}
					}
				}
			}
			if (RkFoundWaterChunk)
			{
				TArray<FExoLooseRockGen> W;
				ScatterChunk(RkTestSeed, RkWaterChunk, RkSpawn, RkHeightAt, RkIsWaterAt, W);
				WaterChunkRocks = W.Num();
				for (const FExoLooseRockGen& RkR : W)
				{
					RkWaterChunkClean &= !RkIsWaterAt(RkR.LocationCm.X, RkR.LocationCm.Y);
					RkWaterChunkClean &= !RkIsWaterAt(RkR.LocationCm.X + WaterProbeCm, RkR.LocationCm.Y) && !RkIsWaterAt(RkR.LocationCm.X - WaterProbeCm, RkR.LocationCm.Y)
						&& !RkIsWaterAt(RkR.LocationCm.X, RkR.LocationCm.Y + WaterProbeCm) && !RkIsWaterAt(RkR.LocationCm.X, RkR.LocationCm.Y - WaterProbeCm);
				}
			}
			Check(RkFoundWaterChunk && RkWaterChunkClean, RkFoundWaterChunk
				? FString::Printf(TEXT("Stage 5.1 rocks: water-bearing chunk (%d, %d) near spawn places %d rock(s), none in water"), RkWaterChunk.X, RkWaterChunk.Y, WaterChunkRocks)
				: FString(TEXT("Stage 5.1 rocks: water-bearing chunk near spawn not found within 14 chunks")));
		}

		// ---- persistence: rocks.exost serialize / parse / file round-trip
		{
			TSet<int32> RkPicked;
			RkPicked.Add(17);
			RkPicked.Add(5);
			RkPicked.Add(2147483647);
			RkPicked.Add(5);
			RkPicked.Add(0);
			RkPicked.Add(-3);
			const FString RkText = ExoLooseRockPersistence::Serialize(20261227u, RkPicked);
			TSet<int32> RkOut;
			const bool RkParse = ExoLooseRockPersistence::Parse(RkText, 20261227u, RkOut);
			const bool RkEqual = RkOut.Num() == 3 && RkOut.Contains(5) && RkOut.Contains(17) && RkOut.Contains(2147483647);
			const bool RkSorted = RkText.StartsWith(TEXT("EXOROCK 1 20261227 3\n")) && RkText.Find(TEXT("R 5\nR 17\nR 2147483647\n")) != INDEX_NONE;
			Check(RkParse && RkEqual && RkSorted, TEXT("Stage 5.1 rocks persistence: serialize -> parse round-trip keeps valid unique ids sorted (zero/negative dropped)"));

			TSet<int32> RkBad;
			RkBad.Add(9);
			const bool RkWrongSeed = !ExoLooseRockPersistence::Parse(RkText, 999u, RkBad) && RkBad.Num() == 0;
			RkBad.Add(9);
			const bool RkCorrupt = !ExoLooseRockPersistence::Parse(TEXT("not a rocks file\nR 5\n"), 20261227u, RkBad) && RkBad.Num() == 0;
			RkBad.Add(9);
			const bool RkBadVersion = !ExoLooseRockPersistence::Parse(TEXT("EXOROCK 2 20261227 1\nR 5\n"), 20261227u, RkBad) && RkBad.Num() == 0;
			RkBad.Add(9);
			const bool RkTruncatedHeader = !ExoLooseRockPersistence::Parse(TEXT("EXOROCK 1 20261227\nR 5\n"), 20261227u, RkBad) && RkBad.Num() == 0;
			RkBad.Add(9);
			const bool RkEmptyText = !ExoLooseRockPersistence::Parse(FString(), 20261227u, RkBad) && RkBad.Num() == 0;
			const bool RkMixed = ExoLooseRockPersistence::Parse(TEXT("EXOROCK 1 20261227 5\nR 42\nR abc\nR 0\nR -5\nR 99999999999\nX 77\nR 43\n\nR 42\n"), 20261227u, RkBad)
				&& RkBad.Num() == 2 && RkBad.Contains(42) && RkBad.Contains(43);
			Check(RkWrongSeed && RkCorrupt && RkBadVersion && RkTruncatedHeader && RkEmptyText && RkMixed,
				TEXT("Stage 5.1 rocks persistence: foreign seed, corrupt header/version, truncated header and empty text are rejected (output cleared); malformed/duplicate record lines are skipped"));

			TSet<int32> RkEmptySet, RkEmptyOut;
			RkEmptyOut.Add(1);
			const bool RkEmptyRound = ExoLooseRockPersistence::Parse(ExoLooseRockPersistence::Serialize(20261227u, RkEmptySet), 20261227u, RkEmptyOut) && RkEmptyOut.Num() == 0;

			const FString RkSlotDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), TEXT("ST5RocksSlot"));
			IFileManager::Get().MakeDirectory(*RkSlotDir, true);
			const FString RkPath = FPaths::Combine(RkSlotDir, ExoLooseRockPersistence::FileName());
			TSet<int32> RkFileOut;
			const bool RkSave = ExoLooseRockPersistence::SaveToFile(RkPath, 20261227u, RkPicked);
			const bool RkNoTmp = !FPaths::FileExists(RkPath + TEXT(".tmp"));
			const bool RkLoad = ExoLooseRockPersistence::LoadFromFile(RkPath, 20261227u, RkFileOut) && RkFileOut.Num() == 3 && RkFileOut.Contains(17) && RkFileOut.Contains(5) && RkFileOut.Contains(2147483647);
			const bool RkLoadWrongSeed = !ExoLooseRockPersistence::LoadFromFile(RkPath, 5u, RkFileOut) && RkFileOut.Num() == 0;
			const bool RkMissing = !ExoLooseRockPersistence::LoadFromFile(FPaths::Combine(RkSlotDir, TEXT("missing.exost")), 20261227u, RkFileOut);
			IFileManager::Get().DeleteDirectory(*RkSlotDir, false, true);
			Check(RkEmptyRound && RkSave && RkNoTmp && RkLoad && RkLoadWrongSeed && RkMissing, TEXT("Stage 5.1 rocks persistence: rocks.exost save/load round-trip (atomic tmp+move, empty set, wrong seed and missing file handled)"));
		}

		// ---- content assets present on disk (meshes, materials, highlight)
		{
			const FString RkContentDir = FPaths::ProjectContentDir();
			bool RkMeshes = true;
			for (int32 I = 1; I <= 5; ++I)
			{
				RkMeshes &= FPaths::FileExists(RkContentDir / FString::Printf(TEXT("Rocks/Meshes/SM_LooseRock_%d.uasset"), I));
			}
			const bool RkMats = FPaths::FileExists(RkContentDir / TEXT("Rocks/Materials/M_RockHighlight.uasset"))
				&& FPaths::FileExists(RkContentDir / TEXT("Rocks/Materials/M_Rock_PBR.uasset"))
				&& FPaths::FileExists(RkContentDir / TEXT("Rocks/Materials/MI_Rock_StoneA.uasset"))
				&& FPaths::FileExists(RkContentDir / TEXT("Rocks/Materials/MI_Rock_Moss.uasset"))
				&& FPaths::FileExists(RkContentDir / TEXT("Rocks/Materials/MI_Rock_Soil.uasset"));
			Check(RkMeshes && RkMats, TEXT("Stage 5.1 rocks assets: SM_LooseRock_1..5, M_Rock_PBR, M_RockHighlight and rock material instances exist under Content/Rocks"));
		}
	}

	// ================================================================ Stage 5.2: held item -> action (Agent TOOLS)
	{
		// ---- item in hand (selected hotbar stack item id) -> held mode + mining spec index (pure helper).
		int32 Idx = -1;
		bool bMapOk = true;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("tool_axe")), Idx) == EExoHeldMode::Axe && Idx == INDEX_NONE;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("tool_mallet")), Idx) == EExoHeldMode::Mallet && Idx == INDEX_NONE;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("tool_pickaxe")), Idx) == EExoHeldMode::Mining && Idx == 4;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("tool_borer")), Idx) == EExoHeldMode::Mining && Idx == 0;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("tool_widebore")), Idx) == EExoHeldMode::Mining && Idx == 1;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("tool_tunnel")), Idx) == EExoHeldMode::Mining && Idx == 2;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("tool_directional")), Idx) == EExoHeldMode::Mining && Idx == 3;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("stone")), Idx) == EExoHeldMode::Hands && Idx == INDEX_NONE;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(FName(TEXT("berries")), Idx) == EExoHeldMode::Hands && Idx == INDEX_NONE;
		bMapOk &= AExoPlayerCharacter::ResolveHeldModeForItem(NAME_None, Idx) == EExoHeldMode::Hands && Idx == INDEX_NONE;
		Check(bMapOk, TEXT("Stage 5.2 tools: item in hand -> action mapping (tool_axe=Axe, tool_mallet=Mallet, tool_pickaxe/drills=Mining with spec index 4/0/1/2/3, stone/berries/empty=Hands)"));

		// ---- Q cycle order over OWNED tool kinds: Axe -> best owned mining tool -> Mallet -> Axe.
		const FName ToolAxe(TEXT("tool_axe"));
		const FName ToolPick(TEXT("tool_pickaxe"));
		const FName ToolMallet(TEXT("tool_mallet"));
		const bool bCycleOk =
			AExoPlayerCharacter::GetNextOwnedToolItemForCycle(NAME_None, false, INDEX_NONE, false) == NAME_None
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolAxe, true, INDEX_NONE, false) == ToolAxe
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(NAME_None, true, INDEX_NONE, false) == ToolAxe
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolAxe, true, 4, false) == ToolPick
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolPick, true, 4, false) == ToolAxe
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolAxe, true, 4, true) == ToolPick
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolPick, true, 4, true) == ToolMallet
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolMallet, true, 4, true) == ToolAxe
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(FName(TEXT("stone")), true, 4, true) == ToolAxe
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolAxe, true, 2, false) == FName(TEXT("tool_tunnel"))
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolAxe, true, INDEX_NONE, true) == ToolMallet
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolMallet, true, INDEX_NONE, true) == ToolAxe
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolPick, false, 4, true) == ToolMallet
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolMallet, false, 4, true) == ToolPick
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(ToolPick, false, 4, false) == ToolPick
			&& AExoPlayerCharacter::GetNextOwnedToolItemForCycle(NAME_None, false, 4, true) == ToolPick;
		Check(bCycleOk, TEXT("Stage 5.2 tools: Q cycle order over owned kinds — Axe -> best owned mining tool -> Mallet -> Axe (unowned kinds skipped, hands start at first owned kind, none owned -> no-op)"));

		const bool bLabelsOk = FString(AExoPlayerCharacter::HeldModeLabel(EExoHeldMode::Axe)) == TEXT("AXE")
			&& FString(AExoPlayerCharacter::HeldModeLabel(EExoHeldMode::Mining)) == TEXT("MINER")
			&& FString(AExoPlayerCharacter::HeldModeLabel(EExoHeldMode::Mallet)) == TEXT("MALLET")
			&& FString(AExoPlayerCharacter::HeldModeLabel(EExoHeldMode::Hands)) == TEXT("HANDS");
		Check(bLabelsOk, TEXT("Stage 5.2 tools: held mode labels AXE / MINER / MALLET / HANDS"));

		// ---- item truly in hand = selected hotbar stack: auto-bound tools land in cells 0..3, switching cells switches the held item.
		UExoInventoryComponent* HandInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
		HandInv->AddToRoot();
		HandInv->GrantItem(FName(TEXT("tool_axe")), 1);
		HandInv->GrantItem(FName(TEXT("tool_pickaxe")), 1);
		HandInv->GrantItem(FName(TEXT("tool_mallet")), 1);
		HandInv->GrantItem(FName(TEXT("tool_borer")), 1);
		HandInv->GrantItem(FName(TEXT("stone")), 12);
		auto HeldItem = [HandInv]() -> FName
		{
			const FExoItemStack Stack = HandInv->GetSelectedHotbarStack();
			return Stack.IsEmpty() ? NAME_None : Stack.ItemId;
		};
		int32 HeldIdx = -1;
		bool bHandOk = HeldItem() == FName(TEXT("tool_axe")) && HandInv->GetSelectedHotbar() == 0
			&& AExoPlayerCharacter::ResolveHeldModeForItem(HeldItem(), HeldIdx) == EExoHeldMode::Axe;
		HandInv->PreviewSelectHotbar(1);
		bHandOk &= HeldItem() == ToolPick && AExoPlayerCharacter::ResolveHeldModeForItem(HeldItem(), HeldIdx) == EExoHeldMode::Mining && HeldIdx == 4;
		HandInv->PreviewSelectHotbar(2);
		bHandOk &= HeldItem() == ToolMallet && AExoPlayerCharacter::ResolveHeldModeForItem(HeldItem(), HeldIdx) == EExoHeldMode::Mallet && HeldIdx == INDEX_NONE;
		HandInv->PreviewSelectHotbar(3);
		bHandOk &= HeldItem() == FName(TEXT("tool_borer")) && AExoPlayerCharacter::ResolveHeldModeForItem(HeldItem(), HeldIdx) == EExoHeldMode::Mining && HeldIdx == 0;
		HandInv->PreviewSelectHotbar(6); // empty cell (stone is not auto-bound) -> hands
		bHandOk &= HeldItem().IsNone() && AExoPlayerCharacter::ResolveHeldModeForItem(HeldItem(), HeldIdx) == EExoHeldMode::Hands;
		HandInv->PreviewSelectHotbar(0);
		bHandOk &= HeldItem() == ToolAxe;
		HandInv->ConsumeItem(ToolAxe, 1); // the axe leaves the inventory: its cell is now empty -> hands
		bHandOk &= HeldItem().IsNone() && AExoPlayerCharacter::ResolveHeldModeForItem(HeldItem(), HeldIdx) == EExoHeldMode::Hands;
		Check(bHandOk, TEXT("Stage 5.2 tools: held item follows the selected hotbar stack (axe cell 0, pickaxe cell 1, mallet cell 2, drill cell 3, empty cell / consumed item -> hands)"));
		HandInv->RemoveFromRoot();
	}

	// ================================================================ Stage 5.2: rivers (Agent RIVERS)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.2: rivers (sources, network, bank confinement, persistence) ---"));
		TArray<FString> RiverPass;
		TArray<FString> RiverFail;
		ExoRiver::SelfTests(RiverPass, RiverFail);
		for (const FString& Label : RiverPass)
		{
			Check(true, Label);
		}
		for (const FString& Label : RiverFail)
		{
			Check(false, Label);
		}
		if (RiverPass.Num() + RiverFail.Num() == 0)
		{
			Check(false, TEXT("Stage 5.2 rivers: ExoRiver::SelfTests produced no checks"));
		}
	}

	// ================================================================ Stage 5.9: water simulation (physics / waves / perf)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.9: water simulation (slope flow, rapids, waterfalls, plunge aeration, waves, determinism) ---"));
		TArray<FString> WaterSimPass;
		TArray<FString> WaterSimFail;
		ExoWaterSim::SelfTests(WaterSimPass, WaterSimFail);
		for (const FString& Label : WaterSimPass)
		{
			Check(true, Label);
		}
		for (const FString& Label : WaterSimFail)
		{
			Check(false, Label);
		}
		if (WaterSimPass.Num() + WaterSimFail.Num() == 0)
		{
			Check(false, TEXT("Stage 5.9 water sim: ExoWaterSim::SelfTests produced no checks"));
		}
	}

	// ================================================================ Stage 6.0: lake mist (colour / budget / placement)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 6.0: water mist (HDR look day/golden/night, budgets, placement) ---"));
		TArray<FString> MistPass;
		TArray<FString> MistFail;
		ExoWaterMist::SelfTests(MistPass, MistFail);
		for (const FString& Label : MistPass)
		{
			Check(true, Label);
		}
		for (const FString& Label : MistFail)
		{
			Check(false, Label);
		}
		if (MistPass.Num() + MistFail.Num() == 0)
		{
			Check(false, TEXT("Stage 6.0 water mist: ExoWaterMist::SelfTests produced no checks"));
		}
	}

	// ================================================================ Stage 5.2: base systems (Agent BACKEND)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.2: base systems (permissions, respawn, queue, transfer, summary, rotor, refund) ---"));
		TArray<FString> BasePass;
		TArray<FString> BaseFail;
		ExoBase::SelfTests(BasePass, BaseFail);
		for (const FString& Label : BasePass)
		{
			Check(true, Label);
		}
		for (const FString& Label : BaseFail)
		{
			Check(false, Label);
		}
		if (BasePass.Num() + BaseFail.Num() == 0)
		{
			Check(false, TEXT("Stage 5.2 base: ExoBase::SelfTests produced no checks"));
		}
	}

	// ================================================================ Stage 5.3: tree pose on first hit (Agent TREEFIX)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.3: tree pose (first-hit shake keeps the spawn transform) ---"));
		// User report #3: the first axe hit made the tree visibly turn to a side and stay turned. The hit
		// shake used to assign a bare tilt quat to the root component (= actor transform), discarding the
		// spawn yaw and leaving the tree at world yaw 0. These checks lock in the pure helpers the actor
		// now uses: rest == spawn rotation, tilt = Q_yaw * Q_tilt(local), zero tilt == rest exactly.
		const float PoseYaws[] = { 0.0f, 37.0f, 90.0f, 137.5f, -122.0f, 211.0f };
		const float PoseHitYaws[] = { 0.0f, 70.0f, 155.0f, -95.0f, -179.0f };
		bool bRestExact = true;
		bool bZeroTiltExact = true;
		bool bTiltIsLocal = true;
		bool bTiltPushesAway = true;
		bool bShakeKeepsHeading = true;
		bool bShakeReturnsExactly = true;
		float MaxHeadingErrorDeg = 0.0f;
		const FVector BaseLoc(800.0, -400.0, 90.0);
		for (float Yaw : PoseYaws)
		{
			const FRotator Rest = ExoTreeMath::StandingRotation(Yaw);
			bRestExact &= Rest.Equals(FRotator(0.0f, FRotator::NormalizeAxis(Yaw), 0.0f), 1e-4f) && FMath::Abs(Rest.Pitch) < 1e-5f && FMath::Abs(Rest.Roll) < 1e-5f;
			const FQuat YawQ(Rest);
			const FVector SpawnForward = Rest.RotateVector(FVector::ForwardVector);
			for (float HitYaw : PoseHitYaws)
			{
				const FVector AxisLocal = ExoTreeMath::StandingShakeAxisLocal(Yaw, HitYaw);
				bZeroTiltExact &= ExoTreeMath::StandingTiltedRotation(Yaw, AxisLocal, 0.0f).Equals(Rest, 1e-4f);
				const float TiltAngle = FMath::DegreesToRadians(1.0f);
				const FRotator Tilted = ExoTreeMath::StandingTiltedRotation(Yaw, AxisLocal, TiltAngle);
				const FQuat TiltQ(Tilted);
				// 1) The relative rotation in the tree's OWN frame (Q_yaw^-1 * Q_world) is exactly the tilt
				//    about the tree-local axis: the tree is NOT spun about world Z (the old bug replaced YawQ entirely).
				const FQuat Rel = YawQ.Inverse() * TiltQ;
				const FVector RelAxis = Rel.GetRotationAxis();
				bTiltIsLocal &= FMath::Abs(Rel.GetAngle()) > 0.9f * TiltAngle
					&& FMath::Abs(Rel.GetAngle()) < 1.1f * TiltAngle
					&& FVector::DotProduct(RelAxis, AxisLocal) > 0.999f;
				// 2) Tipping positive about that local axis moves the top AWAY from the attacker at HitYaw.
				const FVector UpTilted = TiltQ.RotateVector(FVector::UpVector);
				const FVector Away(-FMath::Cos(FMath::DegreesToRadians(HitYaw)), -FMath::Sin(FMath::DegreesToRadians(HitYaw)), 0.0);
				const FVector UpHoriz(UpTilted.X, UpTilted.Y, 0.0);
				bTiltPushesAway &= UpHoriz.Size() > 0.5f * TiltAngle && FVector::DotProduct(UpHoriz.GetSafeNormal(), Away) > 0.999f;
			}
			// 3) Simulate the whole damped shake (same envelope as AExoAlderActor::Tick) and check that the
			//    horizontal heading of the tree stays on the spawn yaw at every sample and that the pose
			//    after the shake is bit-for-bit the spawn transform (location, yaw, zero pitch/roll).
			const FVector AxisLocal = ExoTreeMath::StandingShakeAxisLocal(Yaw, 53.0f);
			const float AmpDeg = 1.2f;
			const float Duration = 0.65f;
			float WorstErr = 0.0f;
			for (int32 Step = 1; Step * 0.02f < Duration; ++Step)
			{
				const float T = Step * 0.02f;
				const float AngleRad = FMath::DegreesToRadians(AmpDeg) * FMath::Exp(-T * 7.0f) * FMath::Sin(T * 2.0f * PI * 5.2f);
				const FRotator R = ExoTreeMath::StandingTiltedRotation(Yaw, AxisLocal, AngleRad);
				const FVector Fwd = R.RotateVector(FVector::ForwardVector);
				const float HeadingErr = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector::DotProduct(FVector(Fwd.X, Fwd.Y, 0.0).GetSafeNormal(), SpawnForward), -1.0f, 1.0f)));
				WorstErr = FMath::Max(WorstErr, HeadingErr);
			}
			MaxHeadingErrorDeg = FMath::Max(MaxHeadingErrorDeg, WorstErr);
			bShakeKeepsHeading &= WorstErr < 0.05f; // 1.2 deg tilt shortens the horizontal projection only (~0.02 deg)
			const FTransform SpawnXf(Rest, BaseLoc, FVector::OneVector);
			const FTransform EndXf(ExoTreeMath::StandingTiltedRotation(Yaw, AxisLocal, 0.0f), BaseLoc, FVector::OneVector);
			bShakeReturnsExactly &= EndXf.Equals(SpawnXf, 1e-4f) && EndXf.GetRotation().Equals(SpawnXf.GetRotation(), 1e-5f) && EndXf.GetLocation().Equals(SpawnXf.GetLocation(), 1e-4f);
		}
		// 4) A concrete regression: tree spawned at yaw 137.5 deg; the old tick's Root->SetRelativeRotation(FQuat(Axis, angle))
		//    followed by Root->SetRelativeRotation(ZeroRotator) produced yaw 0 (a 137.5 deg visible turn).
		const FRotator BuggedEnd = FRotator::ZeroRotator;
		const float TurnBugDeg = FMath::Abs(FRotator::NormalizeAxis(ExoTreeMath::StandingRotation(137.5f).Yaw - BuggedEnd.Yaw));
		const FRotator FixedEnd = ExoTreeMath::StandingTiltedRotation(137.5f, ExoTreeMath::StandingShakeAxisLocal(137.5f, 20.0f), 0.0f);
		const float TurnFixedDeg = FMath::Abs(FRotator::NormalizeAxis(ExoTreeMath::StandingRotation(137.5f).Yaw - FixedEnd.Yaw));
		Check(bRestExact && bZeroTiltExact && bTiltIsLocal && bTiltPushesAway && bShakeKeepsHeading && bShakeReturnsExactly && TurnBugDeg > 90.0f && TurnFixedDeg < 1e-4f,
			FString::Printf(TEXT("Stage 5.3 tree pose: standing rest == spawn rotation (yaw only, pitch/roll 0), zero tilt returns the spawn transform exactly, hit-shake tilt is local (Q_yaw*Q_tilt, never spins about world Z: max heading drift %.4f deg over %d yaws x %d hit sides), tips the top away from the attacker, and the post-shake pose equals the spawn pose (old path turned a yaw 137.5 deg tree to yaw 0: %.1f deg error, fixed: %.4f deg)"),
				MaxHeadingErrorDeg, static_cast<int32>(UE_ARRAY_COUNT(PoseYaws)), static_cast<int32>(UE_ARRAY_COUNT(PoseHitYaws)), TurnBugDeg, TurnFixedDeg));
	}

	// ================================================================ Stage 5.4 build snapping + air projection (Agent BUILDSNAP)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.4: build snapping (all faces, rotated lattices, magnetic assist) + air projection ---"));
		ExoBlocks::EnsureInit();
		const FName Wood(TEXT("wood_block"));
		const FName RefinerId(TEXT("refiner")); // Big (2,1,1)
		const FExoBlockDef* RefinerDef = ExoBlocks::Find(RefinerId);
		const FIntVector RefinerBig = RefinerDef ? ExoBlocks::SizeCellsFor(*RefinerDef, 0) : FIntVector(1, 1, 1);

		auto AddBlock = [&Wood](FExoStructure& S, const FName& DefId, const FIntVector& Cell)
		{
			FExoBlockInstance B;
			B.Index = S.Blocks.Num();
			B.DefId = DefId;
			B.Cell = Cell;
			S.Blocks.Add(B);
		};
		auto MakeMap = [](int32 Id, const FExoStructure& S)
		{
			TMap<int32, TSharedPtr<FExoStructure>> Map;
			Map.Add(Id, MakeShared<FExoStructure>(S));
			return Map;
		};

		// ---- 1) magnetic face snap on all 6 faces of a 1x1x1 block, world-aligned lattice
		{
			FExoStructure S;
			S.Id = 1;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			ExoStructureOps::RebuildOccupancy(S);
			const TMap<int32, TSharedPtr<FExoStructure>> Map = MakeMap(1, S);
			const FVector Normals[6] = { FVector(1,0,0), FVector(-1,0,0), FVector(0,1,0), FVector(0,-1,0), FVector(0,0,1), FVector(0,0,-1) };
			bool bOk = true;
			FString Detail;
			for (int32 F = 0; F < 6; ++F)
			{
				const FVector FaceN = Normals[F];
				const FVector Hit = FVector(50.0, 50.0, 50.0) + FaceN * 50.0;
				const FVector Origin = Hit + FaceN * 200.0;
				ExoGrid::FMagneticBlockPick Pick;
				const bool bPicked = ExoGrid::FindMagneticBlockPick(Map, Origin, -FaceN, 1000.0, 30.0, Pick);
				FIntVector Cell = FIntVector::ZeroValue;
				int32 Kind = -1, FaceAxis = -1, FaceSign = 0;
				const bool bSnap = bPicked && Pick.bHit && Pick.BlockIndex == 0 && Pick.NormalCm.Equals(FaceN, 1e-3)
					&& FVector::Dist(Pick.HitCm, Hit) < 0.5
					&& ExoGrid::SnapMagneticFace(S, 0, Pick, FIntVector(1, 1, 1), false, 0, Cell, Kind, FaceAxis, FaceSign);
				const FIntVector Expected(static_cast<int32>(FaceN.X), static_cast<int32>(FaceN.Y), static_cast<int32>(FaceN.Z));
				const bool bFaceOk = bSnap && Cell == Expected && Kind == 0 && S.IsCellFree(Cell, FIntVector(1, 1, 1))
					&& FaceAxis == (FaceN.Z != 0.0 ? 2 : (FaceN.X != 0.0 ? 0 : 1)) && FaceSign == static_cast<int32>(FaceN[FaceAxis]);
				if (!bFaceOk)
				{
					bOk = false;
					Detail += FString::Printf(TEXT(" [face %d -> cell (%d,%d,%d) axis %d sign %d]"), F, Cell.X, Cell.Y, Cell.Z, FaceAxis, FaceSign);
				}
			}
			Check(bOk, FString::Printf(TEXT("Stage 5.4 build snap: 1x1x1 block snaps flush on ALL 6 faces (top/bottom/±X/±Y -> cell = face normal) in a world-aligned lattice%s"), *Detail));
		}

		// ---- 2) same 6 faces on a 45 deg yawed lattice + stacking above (structure-local up)
		{
			const FQuat Rot(FVector::UpVector, FMath::DegreesToRadians(45.0));
			FExoStructure S;
			S.Id = 2;
			S.OriginCm = FVector(500.0, -300.0, 100.0);
			S.Rotation = Rot;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			ExoStructureOps::RebuildOccupancy(S);
			const TMap<int32, TSharedPtr<FExoStructure>> Map = MakeMap(2, S);
			const FVector Normals[6] = { FVector(1,0,0), FVector(-1,0,0), FVector(0,1,0), FVector(0,-1,0), FVector(0,0,1), FVector(0,0,-1) };
			bool bOk = true;
			bool bStackOk = true;
			FString Detail;
			for (int32 F = 0; F < 6; ++F)
			{
				const FVector LocalN = Normals[F];
				const FVector LocalHit = FVector(50.0, 50.0, 50.0) + LocalN * 50.0;
				const FVector WorldHit = S.OriginCm + Rot.RotateVector(LocalHit);
				const FVector WorldOrigin = S.OriginCm + Rot.RotateVector(LocalHit + LocalN * 200.0);
				const FVector WorldDir = Rot.RotateVector(-LocalN);
				ExoGrid::FMagneticBlockPick Pick;
				const bool bPicked = ExoGrid::FindMagneticBlockPick(Map, WorldOrigin, WorldDir, 1000.0, 30.0, Pick);
				FIntVector Cell;
				int32 Kind = -1, FaceAxis = -1, FaceSign = 0;
				const bool bSnap = bPicked && Pick.bHit && Pick.BlockIndex == 0 && Pick.NormalCm.Equals(Rot.RotateVector(LocalN), 1e-3)
					&& ExoGrid::SnapMagneticFace(S, 0, Pick, FIntVector(1, 1, 1), false, 0, Cell, Kind, FaceAxis, FaceSign);
				const FIntVector Expected(static_cast<int32>(LocalN.X), static_cast<int32>(LocalN.Y), static_cast<int32>(LocalN.Z));
				const FVector GhostWorld = S.CellToWorldCm(Cell);
				const FQuat GhostRot = S.Rotation.GetNormalized();
				const FVector GhostTop = GhostWorld + Rot.RotateVector(FVector(50.0, 50.0, 50.0)); // centre of the cell above
				const FVector ExpectedTop = S.OriginCm + Rot.RotateVector(FVector(50.0, 50.0, 150.0));
				const bool bFaceOk = bSnap && Cell == Expected && S.IsCellFree(Cell, FIntVector(1, 1, 1))
					&& FVector::Dist(GhostWorld, S.CellToWorldCm(Expected)) < 1e-3
					&& FMath::Abs(FVector::DotProduct(GhostRot.GetAxisZ(), FVector::UpVector) - 1.0) < 1e-4;
				if (!bFaceOk)
				{
					bOk = false;
					Detail += FString::Printf(TEXT(" [face %d -> cell (%d,%d,%d)]"), F, Cell.X, Cell.Y, Cell.Z);
				}
				if (LocalN.Z > 0.5)
				{
					bStackOk = Cell == FIntVector(0, 0, 1) && FVector::Dist(GhostTop, ExpectedTop) < 1e-3
						&& FVector::Dist(GhostWorld, S.OriginCm + Rot.RotateVector(FVector(0.0, 0.0, 100.0))) < 1e-3;
				}
			}
			Check(bOk && bStackOk, FString::Printf(TEXT("Stage 5.4 build snap: 45 deg yawed lattice snaps on ALL 6 structure-local faces, ghost min corner = CellToWorldCm, top stacking cell (0,0,1) is exactly one cell above in the rotated lattice%s"), *Detail));
		}

		// ---- 3) small grid (25 cm cells) faces
		{
			FExoStructure S;
			S.Id = 3;
			S.OriginCm = FVector(-200.0, 300.0, 50.0);
			S.Rotation = FQuat(FVector::UpVector, FMath::DegreesToRadians(30.0));
			S.GridKind = 1;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			ExoStructureOps::RebuildOccupancy(S);
			const TMap<int32, TSharedPtr<FExoStructure>> Map = MakeMap(3, S);
			const FVector Normals[6] = { FVector(1,0,0), FVector(-1,0,0), FVector(0,1,0), FVector(0,-1,0), FVector(0,0,1), FVector(0,0,-1) };
			bool bOk = true;
			for (int32 F = 0; F < 6; ++F)
			{
				const FVector LocalN = Normals[F];
				const FVector LocalHit = FVector(12.5, 12.5, 12.5) + LocalN * 12.5;
				const FVector WorldOrigin = S.OriginCm + S.Rotation.RotateVector(LocalHit + LocalN * 100.0);
				ExoGrid::FMagneticBlockPick Pick;
				const bool bPicked = ExoGrid::FindMagneticBlockPick(Map, WorldOrigin, S.Rotation.RotateVector(-LocalN), 1000.0, 30.0, Pick);
				FIntVector Cell = FIntVector::ZeroValue;
				int32 Kind = -1, FaceAxis = -1, FaceSign = 0;
				const bool bSnap = bPicked && Pick.bHit && ExoGrid::SnapMagneticFace(S, 0, Pick, FIntVector(1, 1, 1), false, 0, Cell, Kind, FaceAxis, FaceSign);
				const FIntVector Expected(static_cast<int32>(LocalN.X), static_cast<int32>(LocalN.Y), static_cast<int32>(LocalN.Z));
				bOk &= bSnap && Cell == Expected && FVector::Dist(S.CellToWorldCm(Cell), S.CellToWorldCm(Expected)) < 1e-3;
			}
			Check(bOk, TEXT("Stage 5.4 build snap: Small grid (25 cm) 30 deg yawed lattice snaps on all 6 faces"));
		}

		// ---- 4) multi-cell footprint: 2x1x1 refiner as the aimed block and as the ghost
		{
			FExoStructure S;
			S.Id = 4;
			S.GridKind = 0;
			AddBlock(S, RefinerId, FIntVector(0, 0, 0)); // occupies (0,0,0) and (1,0,0)
			ExoStructureOps::RebuildOccupancy(S);
			const TMap<int32, TSharedPtr<FExoStructure>> Map = MakeMap(4, S);
			auto AimAndSnap = [&S, &Map](const FVector& LocalHit, const FVector& LocalN, const FIntVector& GhostSize, FIntVector& OutCell, int32& OutKind, int32& OutAxis, int32& OutSign) -> bool
			{
				const FVector Origin = LocalHit + LocalN * 200.0;
				ExoGrid::FMagneticBlockPick Pick;
				if (!ExoGrid::FindMagneticBlockPick(Map, Origin, -LocalN, 1000.0, 30.0, Pick) || !Pick.bHit)
				{
					return false;
				}
				return ExoGrid::SnapMagneticFace(S, Pick.BlockIndex, Pick, GhostSize, false, 0, OutCell, OutKind, OutAxis, OutSign);
			};
			FIntVector C1, C2, C3, C4, C5, C6;
			int32 K = -1, A = -1, Sg = 0;
			const bool bTopSame = AimAndSnap(FVector(50, 50, 100), FVector(0, 0, 1), RefinerBig, C1, K, A, Sg) && C1 == FIntVector(0, 0, 1) && S.IsCellFree(C1, RefinerBig);
			const bool bTopRight = AimAndSnap(FVector(150, 50, 100), FVector(0, 0, 1), FIntVector(1, 1, 1), C2, K, A, Sg) && C2 == FIntVector(1, 0, 1);
			const bool bTopLeft = AimAndSnap(FVector(50, 50, 100), FVector(0, 0, 1), FIntVector(1, 1, 1), C3, K, A, Sg) && C3 == FIntVector(0, 0, 1);
			const bool bBottom = AimAndSnap(FVector(150, 50, 0), FVector(0, 0, -1), FIntVector(1, 1, 1), C4, K, A, Sg) && C4 == FIntVector(1, 0, -1);
			const bool bSide = AimAndSnap(FVector(150, 100, 50), FVector(0, 1, 0), FIntVector(1, 1, 1), C5, K, A, Sg) && C5 == FIntVector(1, 1, 0);
			// 2x1x1 ghost on the +X face of a 1x1x1 block
			FExoStructure W;
			W.Id = 5;
			W.GridKind = 0;
			AddBlock(W, Wood, FIntVector(0, 0, 0));
			ExoStructureOps::RebuildOccupancy(W);
			const TMap<int32, TSharedPtr<FExoStructure>> WMap = MakeMap(5, W);
			ExoGrid::FMagneticBlockPick PickW;
			const bool bPickW = ExoGrid::FindMagneticBlockPick(WMap, FVector(300, 50, 50), FVector(-1, 0, 0), 1000.0, 30.0, PickW);
			const bool bSideGhost = bPickW && ExoGrid::SnapMagneticFace(W, PickW.BlockIndex, PickW, RefinerBig, false, 0, C6, K, A, Sg) && C6 == FIntVector(1, 0, 0) && W.IsCellFree(C6, RefinerBig);
			Check(bTopSame && bTopRight && bTopLeft && bBottom && bSide && bSideGhost,
				FString::Printf(TEXT("Stage 5.4 build snap: multi-cell footprints (refiner %dx%dx%d) - 2x1x1 ghost above machine -> (0,0,1); 1x1 ghost lands over the aimed half (right -> (1,0,1), left -> (0,0,1)), bottom -> (1,0,-1), side -> (1,1,0); 2x1x1 ghost beside a 1x1 block -> (1,0,0)"),
					RefinerBig.X, RefinerBig.Y, RefinerBig.Z));
		}

		// ---- 5) magnetic assist tolerance (crosshair slightly off the face)
		{
			FExoStructure S;
			S.Id = 6;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			ExoStructureOps::RebuildOccupancy(S);
			const TMap<int32, TSharedPtr<FExoStructure>> Map = MakeMap(6, S);
			ExoGrid::FMagneticBlockPick PickNear, PickFar;
			// Crosshair 25 cm above the top face: the ray passes 25 cm from the box (<= 30 cm tolerance) -> near miss, face = top (+Z)
			const bool bNear = ExoGrid::FindMagneticBlockPick(Map, FVector(-250, 50, 125), FVector(1, 0, 0), 1000.0, ExoGrid::MagneticToleranceCm, PickNear);
			FIntVector Cell = FIntVector::ZeroValue;
			int32 Kind = -1, A = -1, Sg = 0;
			const bool bNearSnap = bNear && !PickNear.bHit && FMath::IsNearlyEqual(PickNear.MissCm, 25.0, 0.5)
				&& PickNear.NormalCm.Equals(FVector(0, 0, 1), 1e-3)
				&& ExoGrid::SnapMagneticFace(S, PickNear.BlockIndex, PickNear, FIntVector(1, 1, 1), false, 0, Cell, Kind, A, Sg)
				&& Cell == FIntVector(0, 0, 1);
			// 45 cm above the top face: outside the tolerance -> nothing picked
			const bool bFar = !ExoGrid::FindMagneticBlockPick(Map, FVector(-250, 50, 145), FVector(1, 0, 0), 1000.0, ExoGrid::MagneticToleranceCm, PickFar);
			// Hitting real blocks always beats a near miss: ray at x=110 (10 cm from block 0) hits block (1,0,0)
			FExoStructure S2;
			S2.Id = 7;
			S2.GridKind = 0;
			AddBlock(S2, Wood, FIntVector(0, 0, 0));
			AddBlock(S2, Wood, FIntVector(1, 0, 0));
			ExoStructureOps::RebuildOccupancy(S2);
			const TMap<int32, TSharedPtr<FExoStructure>> Map2 = MakeMap(7, S2);
			ExoGrid::FMagneticBlockPick PickHit;
			const bool bHitWins = ExoGrid::FindMagneticBlockPick(Map2, FVector(110, 50, 300), FVector(0, 0, -1), 1000.0, 30.0, PickHit)
				&& PickHit.bHit && PickHit.BlockIndex == 1;
			Check(bNearSnap && bFar && bHitWins,
				TEXT("Stage 5.4 build snap: magnetic assist - crosshair 25 cm off the block still snaps to its top face (near miss, tolerance 30 cm), 45 cm off picks nothing, and a real hit on another block beats a near miss"));
		}

		// ---- 6) cap preference: aiming near the top edge while looking down stacks on top; near the bottom edge looking up stacks below
		{
			FExoStructure S;
			S.Id = 8;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			ExoStructureOps::RebuildOccupancy(S);
			const TMap<int32, TSharedPtr<FExoStructure>> Map = MakeMap(8, S);
			auto SnapRay = [&S, &Map](const FVector& Origin, const FVector& Dir, FIntVector& OutCell, int32& OutAxis, int32& OutSign) -> bool
			{
				ExoGrid::FMagneticBlockPick Pick;
				int32 Kind = -1;
				return ExoGrid::FindMagneticBlockPick(Map, Origin, Dir, 1000.0, 30.0, Pick) && Pick.bHit
					&& ExoGrid::SnapMagneticFace(S, Pick.BlockIndex, Pick, FIntVector(1, 1, 1), false, 0, OutCell, Kind, OutAxis, OutSign);
			};
			FIntVector CTop, CMid, CBottom;
			int32 AT = -1, ST = 0, AM = -1, SM = 0, AB = -1, SB = 0;
			// Hits the +X face 10 cm below the top edge while looking down -> prefers stacking on top (0,0,1)
			const bool bTopEdge = SnapRay(FVector(300, 50, 120), FVector(-1, 0, -0.15).GetSafeNormal(), CTop, AT, ST) && CTop == FIntVector(0, 0, 1) && AT == 2 && ST == 1;
			// Hits the +X face mid-height while looking down -> stays on the side (1,0,0)
			const bool bMid = SnapRay(FVector(300, 50, 80), FVector(-1, 0, -0.15).GetSafeNormal(), CMid, AM, SM) && CMid == FIntVector(1, 0, 0) && AM == 0 && SM == 1;
			// Hits the +X face 10 cm above the bottom edge while looking up -> prefers stacking underneath (0,0,-1)
			const bool bBottomEdge = SnapRay(FVector(300, 50, -20), FVector(-1, 0, 0.15).GetSafeNormal(), CBottom, AB, SB) && CBottom == FIntVector(0, 0, -1) && AB == 2 && SB == -1;
			Check(bTopEdge && bMid && bBottomEdge, TEXT("Stage 5.4 build snap: cap preference - side hit within 14 cm of the top edge while looking down stacks on top (0,0,1), mid-height stays on the side (1,0,0), bottom-edge hit while looking up stacks underneath (0,0,-1)"));
		}

		// ---- 7) horizontal snap (V) keeps grabbing the top face; rotated footprint + collision rejection
		{
			FExoStructure S;
			S.Id = 9;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			ExoStructureOps::RebuildOccupancy(S);
			const TMap<int32, TSharedPtr<FExoStructure>> Map = MakeMap(9, S);
			ExoGrid::FMagneticBlockPick PickSide, PickBottom;
			FIntVector C1, C2;
			int32 K = -1, A = -1, Sg = 0;
			const bool bSide = ExoGrid::FindMagneticBlockPick(Map, FVector(300, 50, 50), FVector(-1, 0, 0), 1000.0, 30.0, PickSide)
				&& ExoGrid::SnapMagneticFace(S, PickSide.BlockIndex, PickSide, FIntVector(1, 1, 1), true, 0, C1, K, A, Sg) && C1 == FIntVector(0, 0, 1);
			const bool bBottom = ExoGrid::FindMagneticBlockPick(Map, FVector(50, 50, -200), FVector(0, 0, 1), 1000.0, 30.0, PickBottom)
				&& ExoGrid::SnapMagneticFace(S, PickBottom.BlockIndex, PickBottom, FIntVector(1, 1, 1), true, 0, C2, K, A, Sg) && C2 == FIntVector(0, 0, 1);

			// rotated footprint sizes
			const FQuat Yaw90(FVector::UpVector, HALF_PI);
			const FQuat Yaw45(FVector::UpVector, FMath::DegreesToRadians(45.0));
			const FQuat Yaw180(FVector::UpVector, PI);
			const FQuat Yaw5(FVector::UpVector, FMath::DegreesToRadians(5.0));
			const bool bRotSize = ExoGrid::RotatedFootprintSize(FIntVector(2, 1, 1), FQuat::Identity) == FIntVector(2, 1, 1)
				&& ExoGrid::RotatedFootprintSize(FIntVector(2, 1, 1), Yaw90) == FIntVector(1, 2, 1)
				&& ExoGrid::RotatedFootprintSize(FIntVector(2, 1, 1), Yaw180) == FIntVector(2, 1, 1)
				&& ExoGrid::RotatedFootprintSize(FIntVector(2, 1, 1), Yaw45) == FIntVector(2, 1, 1)
				&& ExoGrid::RotatedFootprintSize(FIntVector(1, 1, 1), Yaw5) == FIntVector(1, 1, 1);

			// occupied: aimed block (0,0,0) at +Y (ray at x=50, y from 300), 2x1x1 ghost needs (0,1,0)+(1,1,0); (1,1,0) and (-1,1,0) occupied
			// -> FaceAligned, Center (0,1,0) and Edge/Corner (-1,1,0) all overlap -> the preview keeps (0,1,0) and reports Occupied.
			FExoStructure O;
			O.Id = 10;
			O.GridKind = 0;
			AddBlock(O, Wood, FIntVector(0, 0, 0));
			AddBlock(O, Wood, FIntVector(1, 1, 0));
			AddBlock(O, Wood, FIntVector(-1, 1, 0));
			ExoStructureOps::RebuildOccupancy(O);
			const TMap<int32, TSharedPtr<FExoStructure>> OMap = MakeMap(10, O);
			ExoGrid::FMagneticBlockPick PickO;
			FIntVector CO = FIntVector::ZeroValue;
			int32 KO = -1;
			const bool bPickO = ExoGrid::FindMagneticBlockPick(OMap, FVector(50, 300, 50), FVector(0, -1, 0), 1000.0, 30.0, PickO) && PickO.bHit && PickO.BlockIndex == 0;
			const bool bOccSnap = bPickO && ExoGrid::SnapMagneticFace(O, 0, PickO, FIntVector(2, 1, 1), false, 0, CO, KO, A, Sg)
				&& CO == FIntVector(0, 1, 0) && KO == 0 && !O.IsCellFree(CO, FIntVector(2, 1, 1));
			// Without the (-1,1,0) blocker AutoFace slides the 2x1x1 ghost to the free Edge cell (-1,1,0).
			FExoStructure O2 = O;
			O2.Blocks.RemoveAt(2);
			ExoStructureOps::RebuildOccupancy(O2);
			FIntVector CFree = FIntVector::ZeroValue;
			int32 KFree = -1;
			const bool bFreeSlide = ExoGrid::SnapMagneticFace(O2, 0, PickO, FIntVector(2, 1, 1), false, 0, CFree, KFree, A, Sg)
				&& CFree == FIntVector(-1, 1, 0) && KFree == 2 && O2.IsCellFree(CFree, FIntVector(2, 1, 1));
			// rotated refiner footprint (1,2,1 after 90 deg yaw) above the aimed block (0,0,0) is blocked by (0,1,1) and (0,-1,1):
			// FaceAligned/Center/Edge all overlap at (0,0,1), Corner slides to (0,-1,1) which is occupied too -> Occupied.
			FExoStructure R;
			R.Id = 11;
			R.GridKind = 0;
			AddBlock(R, Wood, FIntVector(0, 0, 0));
			AddBlock(R, Wood, FIntVector(0, 1, 1));
			AddBlock(R, Wood, FIntVector(0, -1, 1));
			ExoStructureOps::RebuildOccupancy(R);
			const TMap<int32, TSharedPtr<FExoStructure>> RMap = MakeMap(11, R);
			ExoGrid::FMagneticBlockPick PickR;
			FIntVector CR = FIntVector::ZeroValue;
			int32 KR = -1;
			const FIntVector RotSize = ExoGrid::RotatedFootprintSize(RefinerBig, Yaw90);
			const bool bPickR = ExoGrid::FindMagneticBlockPick(RMap, FVector(50, 50, 300), FVector(0, 0, -1), 1000.0, 30.0, PickR) && PickR.bHit && PickR.BlockIndex == 0;
			const bool bRotCollide = bPickR && ExoGrid::SnapMagneticFace(R, 0, PickR, RotSize, false, 0, CR, KR, A, Sg)
				&& !R.IsCellFree(CR, RotSize) && !R.IsCellFree(FIntVector(0, 0, 1), RotSize) && R.IsCellFree(FIntVector(0, 0, 1), RefinerBig)
				&& R.IsCellFree(FIntVector(1, 0, 1), FIntVector(1, 2, 1));
			Check(bSide && bBottom && bRotSize && bOccSnap && bFreeSlide && bRotCollide,
				TEXT("Stage 5.4 build snap: horizontal snap (V) forces the top face from side/bottom hits; rotated footprint 2x1 -> 1x2 at 90 deg; occupied rotated footprint rejected (FaceAligned reported Occupied), AutoFace Edge slides to a free cell"));
		}

		// ---- 8) projection distance math + surface/air decision + air point snapping
		{
			const bool bStep = FMath::IsNearlyEqual(ExoGrid::AdjustProjectionDistanceCm(600.0f, 1.0f), 650.0f)
				&& FMath::IsNearlyEqual(ExoGrid::AdjustProjectionDistanceCm(600.0f, -1.0f), 550.0f)
				&& FMath::IsNearlyEqual(ExoGrid::AdjustProjectionDistanceCm(600.0f, 120.0f), 650.0f)   // raw wheel delta
				&& FMath::IsNearlyEqual(ExoGrid::AdjustProjectionDistanceCm(600.0f, 240.0f), 700.0f)
				&& FMath::IsNearlyEqual(ExoGrid::AdjustProjectionDistanceCm(600.0f, 0.0f), 600.0f)
				&& FMath::IsNearlyEqual(ExoGrid::AdjustProjectionDistanceCm(2950.0f, 10.0f), 3000.0f)
				&& FMath::IsNearlyEqual(ExoGrid::AdjustProjectionDistanceCm(200.0f, -10.0f), 150.0f)
				&& ExoGrid::DefaultProjectionDistanceCm >= ExoGrid::MinProjectionDistanceCm && ExoGrid::DefaultProjectionDistanceCm <= ExoGrid::MaxProjectionDistanceCm;
			Check(bStep, TEXT("Stage 5.4 air projection: distance steps 50 cm/notch (raw 120-based wheel delta normalised), clamps to 150..3000 cm, default 600 cm"));

			const bool bDecision =
				!ExoGrid::ShouldUseAirProjection(-20.0f, 400.0, 600.0f, true)   // aiming down, ground within projection -> surface
				&& !ExoGrid::ShouldUseAirProjection(-20.5f, 600.0, 600.0f, true) // ground exactly at projection -> surface
				&& ExoGrid::ShouldUseAirProjection(-20.0f, 800.0, 600.0f, true)  // ground farther than projection -> air
				&& ExoGrid::ShouldUseAirProjection(-5.0f, 400.0, 600.0f, true)   // horizontal-ish aim -> air even if ground closer
				&& ExoGrid::ShouldUseAirProjection(-20.0f, 1.0e9, 600.0f, false) // no ground hit -> air
				&& ExoGrid::ShouldUseAirProjection(-9.5f, 200.0, 600.0f, true);  // above pitch threshold -> air
			Check(bDecision, TEXT("Stage 5.4 air projection: ground hit within the projection distance + pitch <= -10 deg lands on the surface; horizontal/upward aim, farther ground or no hit projects in the air"));

			const FVector ViewOrigin(0.0, 0.0, 170.0);
			const FVector AirDir = FVector(1.0, 0.0, -0.05).GetSafeNormal();
			const FVector AirPoint = ExoGrid::AirProjectionTarget(ViewOrigin, AirDir, 600.0f);
			const bool bAirTarget = FMath::IsNearlyEqual(FVector::Dist(ViewOrigin, AirPoint), 600.0, 1e-2)
				&& AirPoint.Equals(ViewOrigin + AirDir * 600.0, 1e-3)
				&& ExoGrid::AirProjectionTarget(ViewOrigin, AirDir, 5000.0f).Equals(ViewOrigin + AirDir * 3000.0, 1e-2); // clamped
			const ExoGrid::FBasis AirBasis = ExoGrid::ComputeFirstBasis(AirPoint, FVector::UpVector, FQuat::Identity, EExoBuildAlign::World, 0);
			const FVector SnappedAir = ExoGrid::SnapPointToLattice(AirPoint, AirBasis, 0);
			const bool bAirSnap = AirBasis.OriginCm.Equals(FVector(500.0, 0.0, 100.0), 1e-3) && SnappedAir.Equals(AirBasis.OriginCm, 1e-3);
			// small grid 25 cm + yaw 90 lattice
			const FVector P(37.0, 61.0, 12.0);
			const ExoGrid::FBasis Yaw90Basis{ FVector::ZeroVector, FQuat(FVector::UpVector, HALF_PI) };
			const bool bLattice = ExoGrid::SnapPointToLattice(FVector(250.0, -20.0, 430.0), ExoGrid::FBasis{ FVector::ZeroVector, FQuat::Identity }, 0).Equals(FVector(200.0, -100.0, 400.0), 1e-3)
				&& ExoGrid::SnapPointToLattice(P, ExoGrid::FBasis{ FVector::ZeroVector, FQuat::Identity }, 1).Equals(FVector(25.0, 50.0, 0.0), 1e-3)
				&& ExoGrid::SnapPointToLattice(P, Yaw90Basis, 0).Equals(FVector(100.0, 0.0, 0.0), 1e-3);
			Check(bAirTarget && bAirSnap && bLattice, TEXT("Stage 5.4 air projection: target = view origin + dir * distance (clamped 3000), snapped to the lattice cell min corner (1 m world: (500,0,100); 25 cm small grid; yaw-90 axes)"));

			// end to end: ground at 480 cm along a -20 deg view ray -> surface at projection 600; air at projection 300
			const FVector GroundOrigin(0.0, 0.0, 170.0);
			const FVector DownDir = FRotator(-20.0f, 0.0f, 0.0f).Vector();
			const double GroundDist = 170.0 / FMath::Sin(FMath::DegreesToRadians(20.0));
			const bool bSurfacePath = !ExoGrid::ShouldUseAirProjection(-20.0f, GroundDist, 600.0f, true);
			const FVector GroundContact = GroundOrigin + DownDir * GroundDist;
			const ExoGrid::FBasis GroundBasis = ExoGrid::ComputeFirstBasis(GroundContact, FVector::UpVector, FRotator(-20.0f, 0.0f, 0.0f).Quaternion(), EExoBuildAlign::Surface, 0);
			const bool bAirPath = ExoGrid::ShouldUseAirProjection(-20.0f, GroundDist, 300.0f, true);
			const FVector AirPoint300 = ExoGrid::AirProjectionTarget(GroundOrigin, DownDir, 300.0f);
			const ExoGrid::FBasis AirBasis300 = ExoGrid::ComputeFirstBasis(AirPoint300, FVector::UpVector, FRotator(-20.0f, 0.0f, 0.0f).Quaternion(), EExoBuildAlign::World, 0);
			const bool bSwitch = bSurfacePath && GroundBasis.OriginCm.Equals(FVector(400.0, 0.0, 0.0), 1e-3) && FMath::IsNearlyEqual(GroundBasis.Rotation.GetAxisZ().Z, 1.0, 1e-4)
				&& bAirPath && AirBasis300.OriginCm.Equals(FVector(200.0, 0.0, 0.0), 1e-3)
				&& FVector::Dist(AirBasis300.OriginCm, AirPoint300) < 175.0 && AirBasis300.OriginCm.Z < 100.0 && GroundBasis.OriginCm.Z > AirBasis300.OriginCm.Z - 1.0;
			Check(bSwitch, TEXT("Stage 5.4 air projection: same -20 deg view lands on the ground when the ground is within the projection distance (surface basis, +Z up) and switches to a floating snapped air cell when the projection distance is shorter than the ground distance"));
		}

		// ---- 9) build component static contract
		{
			const bool bConsts = FMath::IsNearlyEqual(UExoBuildComponent::DefaultProjectionDistanceCm, 600.0f)
				&& FMath::IsNearlyEqual(UExoBuildComponent::MinProjectionDistanceCm, 150.0f)
				&& FMath::IsNearlyEqual(UExoBuildComponent::MaxProjectionDistanceCm, 3000.0f)
				&& FMath::IsNearlyEqual(UExoBuildComponent::ProjectionWheelStepCm, 50.0f)
				&& UExoBuildComponent::SnapKindAir != 0 && UExoBuildComponent::SnapKindAir != 1 && UExoBuildComponent::SnapKindAir != 2
				&& UExoBuildComponent::SnapKindAir != 3 && UExoBuildComponent::SnapKindAir != 4;
			Check(bConsts, TEXT("Stage 5.4 build component: projection constants (600 default, 150..3000 clamp, 50 cm step) and air snap-kind exposed for HUD/QA"));
		}
	}

	// ================================================================ Stage 5.5 suites (AUDIO, MOVEMENT, PICKUPS, SKY)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.5: audio, movement, pickups, sky/time helper suites ---"));
		TArray<FString> P55;
		TArray<FString> F55;
		ExoAudio::SelfTests(P55, F55);
		ExoWaterAudio::SelfTests(P55, F55);
		ExoMovement::SelfTests(P55, F55);
		ExoPickups::SelfTests(P55, F55);
		ExoSky::SelfTests(P55, F55);
		ExoVeh::SelfTests(P55, F55); // Stage 5.6 vehicle physics (wheels / tracks)
		ExoJoints::SelfTests(P55, F55); // Stage 6.0 mechanisms: rotors, pistons, hinges (topology, solver, vehicle steering hinge)
		ExoFar::SelfTests(P55, F55); // Stage 5.6 far-terrain chunk coverage (no far geometry over loaded chunks)
		ExoInterior::SelfTests(P55, F55); // Stage 5.8 interior lighting: sky-visibility probe + exposure cap
		ExoCine::SelfTests(P55, F55); // Stage 5.8 cinematic look: HDR backdrop, lens/fisheye, grade, camera feel
		ExoSeat::SelfTests(P55, F55); // Stage 5.8 pilot seat controls: seated look/snap, K panel toggle, WASD input
		ExoSeatedHud::SelfTests(P55, F55); // Stage 6.0 pilot-seat cockpit HUD model: charge / energy / diagnostics
		for (const FString& Label : P55)
		{
			Check(true, Label);
		}
		for (const FString& Label : F55)
		{
			Check(false, Label);
		}
		if (P55.Num() + F55.Num() == 0)
		{
			Check(false, TEXT("Stage 5.5: helper suites produced no checks"));
		}
	}

	// ================================================================ Stage 5.6 graphics settings helpers (UI)
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.6: expanded graphics settings helpers (ExoGraphics) ---"));
		using namespace ExoGraphics;

		// 1) preset defaults mirror the renderer preset tables
		{
			const FValues Low = DefaultsForPreset(0, false);
			const FValues Med = DefaultsForPreset(1, false);
			const FValues High = DefaultsForPreset(2, false);
			const FValues Ultra = DefaultsForPreset(3, false);
			const bool bOk = FMath::IsNearlyEqual(Low.ViewDistance, 0.5f) && Low.ShadowLevel == ShadowLow && Low.AntiAliasing == AATAA
				&& Low.LumenGI == 0 && Low.Bloom == 1 && Low.Clouds == CloudsOff && Low.WaterQuality == 0 && Low.WaterMist == 0 && Low.MountainFog == 0
				&& FMath::IsNearlyEqual(Med.ViewDistance, 0.6f) && Med.ShadowLevel == ShadowMedium && Med.AntiAliasing == AATAA
				&& Med.LumenGI == 1 && Med.Reflections == 0 && Med.Bloom == 1 && Med.Clouds == CloudsFull && Med.WaterQuality == 1 && Med.WaterMist == 1
				&& FMath::IsNearlyEqual(High.ViewDistance, 1.0f) && High.ShadowLevel == ShadowHigh && High.AntiAliasing == AATSR
				&& High.LumenGI == 1 && High.Reflections == 1 && High.Clouds == CloudsFull && High.WaterQuality == 2 && High.WaterMist == 1
				&& Ultra.AntiAliasing == AATSR && Ultra.WaterQuality == 3 && Ultra.ShadowLevel == ShadowHigh
				&& Med.MotionBlur == 0 && Med.LensFlare == 0 && Med.FarTerrain == 1 && Med.Animations == 1 && Med.ScreenPercentage == 100
				&& Med.MaxFPS == 0 && Med.VSync == 0 && FMath::IsNearlyEqual(Med.GrassDensity, 1.0f) && FMath::IsNearlyEqual(Med.FarTerrainDistance, 2800.0f);
			Check(bOk, TEXT("Stage 5.6 graphics presets: Low/Medium/High/Ultra defaults mirror the preset tables (view distance, shadow level, AA mode, Lumen, clouds, water, ...)"));
		}

		// 2) «Минимум (слабый ПК)»: everything off / minimum (except resolution and the 60 FPS cap)
		{
			const FValues M = DefaultsForPreset(1, true);
			const bool bOk = FMath::IsNearlyEqual(M.ViewDistance, 0.20f) && M.ShadowLevel == ShadowOff && M.AntiAliasing == AAOff
				&& M.LumenGI == 0 && M.Reflections == 0 && M.Bloom == 0 && M.MotionBlur == 0 && M.LensFlare == 0
				&& M.Clouds == CloudsOff && M.MountainFog == 0 && M.SkyBodies == 0 && M.WaterQuality == 0 && M.WaterMist == 0
				&& M.FarTerrain == 0 && FMath::IsNearlyEqual(M.FarTerrainDistance, 400.0f) && M.GrassDensity == 0.0f && M.Animations == 0
				&& M.ScreenPercentage == 50 && M.MaxFPS == 60 && M.VSync == 0;
			Check(bOk, TEXT("Stage 5.6 graphics minimum preset: shadows/AA/Lumen/reflections/bloom/clouds/fog/stars/water mist/far terrain/grass/animations all off, 20% view distance, 50% screen percentage, 400 m far terrain, 60 FPS cap"));
		}

		// 3) clamping of the persisted ranges (incl. NaN safety)
		{
			const bool bOk = FMath::IsNearlyEqual(ClampViewDistance(0.05f), 0.20f) && FMath::IsNearlyEqual(ClampViewDistance(9.0f), 1.50f)
				&& FMath::IsNearlyEqual(ClampViewDistance(NAN), 0.6f)
				&& FMath::IsNearlyEqual(ClampScreenPercentage(10.0f), 50.0f) && FMath::IsNearlyEqual(ClampScreenPercentage(150.0f), 100.0f)
				&& ClampGrassDensity(-1.0f) == 0.0f && ClampGrassDensity(5.0f) == 1.0f
				&& FMath::IsNearlyEqual(ClampFarTerrainMeters(100.0f), 400.0f) && FMath::IsNearlyEqual(ClampFarTerrainMeters(9999.0f), 4000.0f)
				&& ClampShadowLevel(-3) == 0 && ClampShadowLevel(9) == 3 && ClampAntiAliasing(-1) == 0 && ClampAntiAliasing(7) == 3
				&& ClampClouds(9) == 2 && ClampClouds(-1) == 0 && ClampWaterQuality(9) == 3 && ClampWaterQuality(-1) == 0;
			Check(bOk, TEXT("Stage 5.6 graphics clamping: view distance 0.20..1.50 (NaN -> 0.6), screen percentage 50..100, grass 0..1, far terrain 400..4000 m, shadow/AA 0..3, clouds 0..2, water 0..3"));
		}

		// 4) FPS cap options
		{
			const TArray<int32>& Opts = MaxFPSOptions();
			const bool bList = Opts.Num() == 9 && Opts[0] == 0 && Opts[1] == 30 && Opts[2] == 60 && Opts[3] == 75 && Opts[4] == 90
				&& Opts[5] == 120 && Opts[6] == 144 && Opts[7] == 165 && Opts[8] == 240;
			const bool bClamp = ClampMaxFPS(0) == 0 && ClampMaxFPS(-5) == 0 && ClampMaxFPS(10) == 30 && ClampMaxFPS(50) == 60
				&& ClampMaxFPS(70) == 75 && ClampMaxFPS(100) == 90 && ClampMaxFPS(130) == 120 && ClampMaxFPS(150) == 144
				&& ClampMaxFPS(160) == 165 && ClampMaxFPS(200) == 165 && ClampMaxFPS(1000) == 240;
			Check(bList && bClamp, TEXT("Stage 5.6 FPS cap: options Off/30/60/75/90/120/144/165/240; invalid / negative -> Off, other values snap to the nearest allowed cap"));
		}

		// 5) renderer cvar mappings: AA method, legacy AA key, shadow cvars, bloom
		{
			const bool bAA = AAMethodForMode(AAOff) == 0 && AAMethodForMode(AAFXAA) == 1 && AAMethodForMode(AATAA) == 2 && AAMethodForMode(AATSR) == 4
				&& LegacyAAForMode(AATSR) == 0 && LegacyAAForMode(AATAA) == 1 && ModeFromLegacyAA(0) == AATSR && ModeFromLegacyAA(1) == AATAA;
			const bool bShadow = ShadowCVarQualityForLevel(0) == 0 && ShadowCVarQualityForLevel(1) == 1 && ShadowCVarQualityForLevel(2) == 2 && ShadowCVarQualityForLevel(3) == 3
				&& ShadowDistanceFieldForLevel(0) == 0 && ShadowDistanceFieldForLevel(1) == 1 && ShadowDistanceFieldForLevel(3) == 1
				&& ShadowContactForLevel(0) == 0 && ShadowContactForLevel(1) == 0 && ShadowContactForLevel(2) == 1 && ShadowContactForLevel(3) == 1
				&& FString(ShadowBiasForLevel(0)) == TEXT("2.0") && FString(ShadowBiasForLevel(1)) == TEXT("2.0")
				&& FString(ShadowBiasForLevel(2)) == TEXT("2.0") && FString(ShadowBiasForLevel(3)) == TEXT("0");
			const bool bBloom = BloomQualityForPreset(0) == 2 && BloomQualityForPreset(1) == 3 && BloomQualityForPreset(2) == 4 && BloomQualityForPreset(3) == 5;
			Check(bAA && bShadow && bBloom, TEXT("Stage 5.6 graphics mappings: AA mode -> r.AntiAliasingMethod (0/1/2/4) + legacy AA key migration (0 -> TSR, 1 -> TAA); shadow level -> r.ShadowQuality 0..3, DF shadows, contact shadows, VSM bias (Off/Low/Medium 2.0, High 0); bloom quality per preset"));
		}
	}

	// ================================================================ Stage 5.7 OPT-CONFIG: preset tables <-> stored graphics keys
	{
		UE_LOG(LogExoWorld, Display, TEXT("--- Stage 5.7: preset tables <-> ExoGraphics defaults, stored-settings reconcile helpers ---"));
		using namespace ExoGraphics;

		// 6) stored-settings bookkeeping encoding (GraphicsPresetApplied: 0..3 = preset, +4 = «Минимум»)
		{
			const bool bOk = EncodeAppliedGraphicsPreset(1, false) == 1 && EncodeAppliedGraphicsPreset(0, true) == 4
				&& EncodeAppliedGraphicsPreset(3, false) == 3 && EncodeAppliedGraphicsPreset(3, true) == 7
				&& EncodeAppliedGraphicsPreset(9, false) == 3 && EncodeAppliedGraphicsPreset(-2, true) == 4
				&& DecodeAppliedGraphicsPreset(0) == 0 && DecodeAppliedGraphicsPreset(2) == 2 && DecodeAppliedGraphicsPreset(4) == 0
				&& DecodeAppliedGraphicsPreset(7) == 3 && DecodeAppliedGraphicsPreset(-1) == INDEX_NONE && DecodeAppliedGraphicsPreset(8) == INDEX_NONE
				&& IsAppliedGraphicsPresetMinimum(4) && IsAppliedGraphicsPresetMinimum(7) && !IsAppliedGraphicsPresetMinimum(3) && !IsAppliedGraphicsPresetMinimum(-1)
				&& GraphicsTableVersion() == 2;
			Check(bOk, TEXT("Stage 5.7 GraphicsPresetApplied: encodes preset 0..3 + 4 for «Минимум», decodes back (invalid -> -1), table version = 2"));
		}

		// 7) re-seed decision table (ShouldReseedGraphicsKeys)
		{
			const int32 None = INDEX_NONE;
			const bool bExplicitAlways = ShouldReseedGraphicsKeys(true, 1, 1, 0, 1) && ShouldReseedGraphicsKeys(true, 2, 2, 0, 2);
			const bool bSteady = !ShouldReseedGraphicsKeys(false, 1, 1, 0, 1) && !ShouldReseedGraphicsKeys(false, 3, 3, 0, 3);
			const bool bLegacySamePresetKeeps = !ShouldReseedGraphicsKeys(false, 1, None, 0, 1) && !ShouldReseedGraphicsKeys(false, 0, None, 1, 0);
			const bool bFirstRunKeeps = !ShouldReseedGraphicsKeys(false, -1, None, 0, 1);
			const bool bLegacyOtherPresetReseeds = ShouldReseedGraphicsKeys(false, 1, None, 0, 2) && ShouldReseedGraphicsKeys(false, 3, None, 0, 1);
			const bool bAppliedOtherPresetReseeds = ShouldReseedGraphicsKeys(false, 1, 2, 0, 1) && ShouldReseedGraphicsKeys(false, 2, 1, 0, 2);
			const bool bStoredKeyMismatchReseeds = ShouldReseedGraphicsKeys(false, 2, 1, 0, 1);
			const bool bMinimumState = !ShouldReseedGraphicsKeys(false, 0, 4, 1, 0) && ShouldReseedGraphicsKeys(false, 0, 4, 0, 0)
				&& ShouldReseedGraphicsKeys(false, 0, 0, 1, 0) && !ShouldReseedGraphicsKeys(false, 1, 1, 0, 1);
			Check(bExplicitAlways && bSteady && bLegacySamePresetKeeps && bFirstRunKeeps && bLegacyOtherPresetReseeds && bAppliedOtherPresetReseeds && bStoredKeyMismatchReseeds && bMinimumState,
				TEXT("Stage 5.7 re-seed logic: explicit preset command always re-seeds; legacy save with the same preset / first run / steady state keep the user's keys; changed preset (stored key or GraphicsPresetApplied) or «Минимум» state mismatch re-seeds"));
		}

		// 8) preset cvar tables <-> ExoGraphics::DefaultsForPreset (overlapping keys) + new Stage 5.7 knobs in all 4 tables
		{
			auto TableStr = [](int32 PresetIdx, const TCHAR* Name) -> FString
			{
				FString Value;
				UExoQualitySubsystem::GetPresetCVarValue(static_cast<EExoQualityPreset>(PresetIdx), Name, Value);
				return Value;
			};
			const TCHAR* SkyCvarNames[] = {
				TEXT("r.ViewDistanceScale"), TEXT("r.AntiAliasingMethod"), TEXT("r.DynamicGlobalIlluminationMethod"), TEXT("r.Lumen.DiffuseIndirect.Allow"),
				TEXT("r.Lumen.Reflections.Allow"), TEXT("r.BloomQuality"), TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), TEXT("r.Shadow.Virtual.Enable"),
				TEXT("Exo.Sky.Clouds"), TEXT("Exo.Sky.MountainFog"), TEXT("Exo.Sky.CaptureAngleDegrees"), TEXT("Exo.Sky.CaptureIntervalSeconds"),
				TEXT("Exo.Veg.ShrubShadows"), TEXT("Exo.Veg.WPO.CullCm"), TEXT("Exo.Veg.WPO.Velocity"), TEXT("Exo.Tree.WPO.CullCm"), TEXT("Exo.Tree.WPO.Velocity"), TEXT("Exo.Rock.Shadows"),
				TEXT("r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget"), TEXT("r.Lumen.IrradianceFieldGather.GridResolution"),
				TEXT("r.TranslucencyLightingVolume.Dim"), TEXT("r.SSS.Quality"), TEXT("r.SSS.SampleSet"),
				TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles"), TEXT("r.VolumetricFog"), TEXT("r.ScreenPercentage") };
			bool bAllPresent = true;
			FString MissingList;
			for (int32 p = 0; p < 4; ++p)
			{
				for (const TCHAR* Name : SkyCvarNames)
				{
					FString Value;
					if (!UExoQualitySubsystem::GetPresetCVarValue(static_cast<EExoQualityPreset>(p), Name, Value) || Value.IsEmpty())
					{
						bAllPresent = false;
						MissingList += FString::Printf(TEXT("%d:%s "), p, Name);
					}
				}
			}
			Check(bAllPresent, FString::Printf(TEXT("Stage 5.7 preset tables: all 4 presets define the full set of overlapping + new Stage 5.7 cvars (missing: %s)"), MissingList.IsEmpty() ? TEXT("none") : *MissingList));

			bool bMirror = true;
			FString MirrorMismatch;
			for (int32 p = 0; p < 4; ++p)
			{
				const EExoQualityPreset Preset = static_cast<EExoQualityPreset>(p);
				const FValues D = DefaultsForPreset(p, false);
				auto Expect = [&](const TCHAR* Name, const FString& Expected)
				{
					const FString Actual = TableStr(p, Name);
					if (!Actual.Equals(Expected, ESearchCase::IgnoreCase))
					{
						bMirror = false;
						MirrorMismatch += FString::Printf(TEXT("%d:%s=%s!=%s "), p, Name, *Actual, *Expected);
					}
				};
				Expect(TEXT("r.ViewDistanceScale"), FString::SanitizeFloat(D.ViewDistance));
				Expect(TEXT("r.AntiAliasingMethod"), FString::FromInt(AAMethodForMode(D.AntiAliasing)));
				Expect(TEXT("r.DynamicGlobalIlluminationMethod"), D.LumenGI ? TEXT("1") : TEXT("0"));
				Expect(TEXT("r.Lumen.DiffuseIndirect.Allow"), D.LumenGI ? TEXT("1") : TEXT("0"));
				Expect(TEXT("r.Lumen.Reflections.Allow"), D.Reflections ? TEXT("1") : TEXT("0"));
				Expect(TEXT("r.BloomQuality"), FString::FromInt(D.Bloom ? BloomQualityForPreset(p) : 0));
				Expect(TEXT("r.Shadow.Virtual.Enable"), D.ShadowLevel > ShadowOff ? TEXT("1") : TEXT("0"));
				Expect(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), ShadowBiasForPresetLevel(D.ShadowLevel, p));
				Expect(TEXT("Exo.Sky.Clouds"), D.Clouds <= 0 ? TEXT("0") : (D.Clouds == 1 ? TEXT("1") : TEXT("2")));
				Expect(TEXT("Exo.Sky.MountainFog"), D.MountainFog ? TEXT("1") : TEXT("0"));
				Expect(TEXT("Exo.Veg.ShrubShadows"), p == 3 ? TEXT("1") : TEXT("0"));
				Expect(TEXT("Exo.Veg.WPO.CullCm"), p == 0 ? TEXT("1700") : (p == 1 ? TEXT("2600") : (p == 2 ? TEXT("3400") : TEXT("4200"))));
				Expect(TEXT("Exo.Veg.WPO.Velocity"), TEXT("0"));
				Expect(TEXT("Exo.Tree.WPO.CullCm"), p == 0 ? TEXT("6000") : (p == 1 ? TEXT("8500") : (p == 2 ? TEXT("11000") : TEXT("13000"))));
				Expect(TEXT("Exo.Tree.WPO.Velocity"), TEXT("0"));
				Expect(TEXT("Exo.Rock.Shadows"), TEXT("0"));
				Expect(TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles"), p == 0 ? TEXT("2") : (p == 1 ? TEXT("2") : (p == 2 ? TEXT("3") : TEXT("4"))));
				Expect(TEXT("r.TranslucencyLightingVolume.Dim"), p == 0 ? TEXT("32") : (p == 1 ? TEXT("48") : TEXT("64")));
				Expect(TEXT("r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget"), p == 0 ? TEXT("50") : (p == 1 ? TEXT("70") : TEXT("400")));
				Expect(TEXT("r.Lumen.IrradianceFieldGather.GridResolution"), p == 0 ? TEXT("32") : (p == 1 ? TEXT("48") : TEXT("64")));
				Expect(TEXT("r.SSS.SampleSet"), p == 0 ? TEXT("0") : (p == 1 ? TEXT("1") : TEXT("2")));
				Expect(TEXT("r.ScreenPercentage"), FString::FromInt(D.ScreenPercentage));
				if (UExoQualitySubsystem::WaterQualityForPreset(Preset) != D.WaterQuality || UExoQualitySubsystem::WaterMistForPreset(Preset) != D.WaterMist)
				{
					bMirror = false;
					MirrorMismatch += FString::Printf(TEXT("%d:water=%d/%d!=%d/%d "), p, UExoQualitySubsystem::WaterQualityForPreset(Preset), UExoQualitySubsystem::WaterMistForPreset(Preset), D.WaterQuality, D.WaterMist);
				}
			}
			Check(bMirror, FString::Printf(TEXT("Stage 5.7 preset tables <-> DefaultsForPreset overlap guard: view distance, AA, Lumen GI/reflections, bloom, VSM enable + bias, clouds, mountain fog, sky capture, freeze cycles, veg/rock WPO + shadows, IFG budget/grid, TLV dim, SSS samples, water quality/mist, screen percentage agree for all 4 presets (mismatches: %s)"), MirrorMismatch.IsEmpty() ? TEXT("none") : *MirrorMismatch));

			// Medium must be the real Medium: TAA, 0.6 view distance, bias 2.0, clouds on without Lumen reflections, no volumetric fog.
			const bool bMediumOk = TableStr(1, TEXT("r.ViewDistanceScale")) == TEXT("0.6") && TableStr(1, TEXT("r.AntiAliasingMethod")) == TEXT("2")
				&& TableStr(1, TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional")) == TEXT("2.0") && TableStr(1, TEXT("r.Lumen.Reflections.Allow")) == TEXT("0")
				&& TableStr(1, TEXT("r.VolumetricFog")) == TEXT("0") && TableStr(0, TEXT("Exo.Sky.Clouds")) == TEXT("0") && TableStr(1, TEXT("Exo.Sky.Clouds")) == TEXT("2")
				&& FString(ShadowBiasForPresetLevel(ShadowMedium, 1)) == TEXT("2.0") && FString(ShadowBiasForPresetLevel(ShadowHigh, 2)) == TEXT("0")
				&& FString(ShadowBiasForPresetLevel(ShadowHigh, 3)) == TEXT("-0.5") && FString(ShadowBiasForPresetLevel(ShadowOff, 3)) == TEXT("2.0");
			Check(bMediumOk, TEXT("Stage 5.7 Medium/Low preset sanity: Medium = 0.6 view distance / TAA / VSM bias 2.0 / Lumen IFG on / reflections off / volumetric clouds + fog puffs; Low = clouds off; preset-aware VSM bias (Medium 2.0, High 0, Ultra -0.5)"));
		}
	}

	UE_LOG(LogExoWorld, Display, TEXT("=== Self-test finished: %d checks, %d failures ==="), GChecks, GFailures);
	return GFailures == 0 ? 0 : 1;
}
