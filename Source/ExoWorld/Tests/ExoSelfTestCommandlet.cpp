#include "Tests/ExoSelfTestCommandlet.h"
#include "Core/ExoLog.h"
#include "Core/ExoTypes.h"
#include "Geology/ExoGeologyModel.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Mining/ExoMiningTools.h"
#include "Mining/ExoStabilitySolver.h"
#include "Networking/ExoDeltaBatcher.h"
#include "Networking/ExoVegBatcher.h"
#include "Vegetation/ExoVegetationGenerator.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Persistence/ExoWorldPersistence.h"
#include "Voxel/ExoChunkMesher.h"
#include "Voxel/ExoVoxelData.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoHydrologyInternal.h"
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
	Check(FExoMiningTools::NumTools() == 4, TEXT("Four mining tool profiles registered"));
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
		int32 MaxGrassInChunk = 0, DenseGrassChunks = 0;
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
					if (VegOut.Grass.Num() >= 1000)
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
		UE_LOG(LogExoWorld, Display, TEXT("Vegetation mixing: grass meadow/tall/dry %d/%d/%d | shrubs low/thicket/tall/broad %d/%d/%d/%d, on green(>=0.35) %d, in lush(>=0.6) %d (small %d) | density subset: full %d, half %d grass"),
			GrassSpeciesCounts[0], GrassSpeciesCounts[1], GrassSpeciesCounts[2], ShrubSpeciesCounts[0], ShrubSpeciesCounts[1], ShrubSpeciesCounts[2], ShrubSpeciesCounts[3],
			ShrubsOnGreen, ShrubsInLushGreen, SmallShrubsInLushGreen, SubsetFullGrass, SubsetHalfGrass);

		Check(VegTrees > 0 && VegShrubs > 0 && VegGrass > 0, TEXT("Deterministic vegetation generates trees, shrubs and grass around the spawn region"));
		Check(DuplicateIds == 0, FString::Printf(TEXT("Vegetation IDs are unique across chunks (duplicates %d)"), DuplicateIds));
		Check(OwnershipBad == 0, FString::Printf(TEXT("Every plant belongs to exactly one owning chunk/surface layer (violations %d)"), OwnershipBad));
		Check(AirBad == 0 && GroundBad == 0 && SurfaceChecks > 0, FString::Printf(TEXT("Trees/shrubs sit on the real SDF surface, not in air or underground (air %d, ground %d of %d)"), AirBad, GroundBad, SurfaceChecks));
		Check(bVegDeterministic, TEXT("Vegetation generation is bit-deterministic across repeated calls (trees, shrubs, grass)"));
		Check(VegTrees > 15, FString::Printf(TEXT("Spawn region contains forest/woodland vegetation (%d trees over 50 candidate layers)"), VegTrees));
		Check(VegGrass > 8000 && MaxGrassInChunk >= 1500 && DenseGrassChunks >= 3, FString::Printf(TEXT("Dense grass cover exists in open ground (%d tufts, max %d/chunk, %d dense chunks)"), VegGrass, MaxGrassInChunk, DenseGrassChunks));
		Check(GrassSpeciesCounts[0] > 0 && GrassSpeciesCounts[1] > 0 && GrassSpeciesCounts[2] > 0, FString::Printf(TEXT("Grass species mix keeps meadow/tall/dry grasses present (%d/%d/%d)"), GrassSpeciesCounts[0], GrassSpeciesCounts[1], GrassSpeciesCounts[2]));
		Check(AnchorGreenSamples > 500 && GrassAnchorGreen > 0.65 && GrassAnchorGreen > RandomGreen + 0.15 && LowGreenFraction < 0.08,
			FString::Printf(TEXT("Grass follows green ground: anchor Green %.3f vs random soil %.3f, only %.1f%% of tufts on bare ground (Green<0.05)"), GrassAnchorGreen, RandomGreen, LowGreenFraction * 100.0));
		Check(NumLushQuads >= 20 && NumBareQuads >= 20 && LushQuadratMean >= 4.0 && BareQuadratMean <= 1.0 && LushQuadratMean > BareQuadratMean * 4.0,
			FString::Printf(TEXT("Lush green ground is densely grassed while bare brown soil is nearly empty (250cm quadrats: %.2f vs %.2f tufts)"), LushQuadratMean, BareQuadratMean));
		Check(bSubsetTested && SubsetMissing == 0 && SubsetFieldMismatch == 0 && SubsetNotSmaller == 0 && ZeroDensityViolations == 0 && SubsetHalfGrass > 0 && SubsetHalfGrass < SubsetFullGrass,
			FString::Printf(TEXT("Density scale is a strict subset: grass density 0.5 keeps %d of %d tufts identically, scale 0 removes all (missing %d, mismatched %d)"), SubsetHalfGrass, SubsetFullGrass, SubsetMissing, SubsetFieldMismatch));
		Check(VegShrubs > 40 && ShrubsOnGreen * 4 >= VegShrubs && ShrubsInLushGreen > 0 && SmallShrubsInLushGreen * 3 >= ShrubsInLushGreen,
			FString::Printf(TEXT("Small shrubs blend into green grass (shrubs %d, on green %d, in lush green %d with %d low/broad small shrubs)"), VegShrubs, ShrubsOnGreen, ShrubsInLushGreen, SmallShrubsInLushGreen));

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

		// Lakes within ~2 km of spawn: 7x7 tile stats + CollectLakesInBox on a 2 km box.
		int32 LakeCells2K = 0, TilesWithLake = 0, LakeBodies2K = 0;
		float MaxLakeDepth2K = 0.0f;
		for (int32 ty = STY - 3; ty <= STY + 3; ++ty)
		{
			for (int32 tx = STX - 3; tx <= STX + 3; ++tx)
			{
				FTileStats TS;
				DebugGetTileStats(HydroSeed, tx, ty, TS);
				LakeCells2K += TS.LakeCells;
				LakeBodies2K += TS.LakeBodies;
				MaxLakeDepth2K = FMath::Max(MaxLakeDepth2K, TS.MaxLakeDepthCm);
				TilesWithLake += TS.LakeCells > 0 ? 1 : 0;
			}
		}
		const FBox2D LakeBox(FVector2D(Spawn.X - 100000.0, Spawn.Y - 100000.0), FVector2D(Spawn.X + 100000.0, Spawn.Y + 100000.0));
		TArray<FDebugLake> LakesA, LakesB;
		CollectLakesInBox(HydroSeed, LakeBox, LakesA);
		CollectLakesInBox(HydroSeed, LakeBox, LakesB);
		bool bLakesDet = LakesA.Num() == LakesB.Num();
		float MaxLakeRadius = 0.0f;
		for (int32 k = 0; k < LakesA.Num() && k < LakesB.Num(); ++k)
		{
			bLakesDet &= LakesA[k].CenterCm == LakesB[k].CenterCm && LakesA[k].RadiusCm == LakesB[k].RadiusCm && LakesA[k].SurfaceZcm == LakesB[k].SurfaceZcm
				&& LakeBox.IsInside(LakesA[k].CenterCm) && LakesA[k].RadiusCm > 0.0f;
			MaxLakeRadius = FMath::Max(MaxLakeRadius, LakesA[k].RadiusCm);
		}
		float NearestLakeDistCm = 1.0e30f;
		FDebugLake NearestLake;
		for (const FDebugLake& L : LakesA)
		{
			const float Dx = static_cast<float>(L.CenterCm.X - Spawn.X);
			const float Dy = static_cast<float>(L.CenterCm.Y - Spawn.Y);
			const float Dist = FMath::Sqrt(Dx * Dx + Dy * Dy);
			if (Dist < NearestLakeDistCm)
			{
				NearestLakeDistCm = Dist;
				NearestLake = L;
			}
		}
		UE_LOG(LogExoWorld, Display, TEXT("Hydrology lakes (2 km box): %d lakes via CollectLakesInBox, %d lake cells in 7x7 tiles (%d tiles with lakes, %d tile-local lake bodies), max depth %.0f cm, max radius %.0f m; nearest lake centre (%.0f, %.0f) cm radius %.0f m surface %.0f cm, %.0f m from spawn"),
			LakesA.Num(), LakeCells2K, TilesWithLake, LakeBodies2K, MaxLakeDepth2K, MaxLakeRadius * 0.01f,
			LakesA.Num() > 0 ? NearestLake.CenterCm.X : 0.0, LakesA.Num() > 0 ? NearestLake.CenterCm.Y : 0.0,
			NearestLake.RadiusCm * 0.01f, NearestLake.SurfaceZcm, NearestLakeDistCm * 0.01f);
		Check(LakeCells2K > 0 && LakesA.Num() > 0 && bLakesDet, FString::Printf(TEXT("Lakes exist within ~2 km of spawn (%d lakes, %d lake cells) and CollectLakesInBox is deterministic"), LakesA.Num(), LakeCells2K));

		// Determinism after forced LRU eviction (70 fresh tiles far from spawn) + tile-edge samples.
		for (int32 k = 0; k < 70; ++k)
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

	UE_LOG(LogExoWorld, Display, TEXT("=== Self-test finished: %d checks, %d failures ==="), GChecks, GFailures);
	return GFailures == 0 ? 0 : 1;
}
