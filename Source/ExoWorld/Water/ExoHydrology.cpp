#include "Water/ExoHydrology.h"
#include "Water/ExoHydrologyInternal.h"
#include "Core/ExoLog.h"
#include "WorldGen/ExoNoise.h"
#include "WorldGen/ExoWorldGenerator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <queue>
#include <vector>

/**
 * Stage 3 — deterministic global hydrology (Agent A3).
 *
 * Pure function of (WorldSeed, world position). The world is partitioned into 256 m hydrology
 * tiles (TileSizeCm). Each tile is evaluated on an 8 m grid with a 20-cell padding ring (160 m)
 * so flow accumulation, priority-flood lake levels and backwater see far beyond the tile edge;
 * only the 32x32 core plus a 2-cell query ring is stored in a thread-safe 64-entry LRU tile cache.
 * Base terrain heights come from FExoWorldGenerator::GetHeightCm through a second 64x64-cell
 * (512 m) LRU height-block cache, so neighbouring tiles share height samples.
 *
 * Per tile pipeline (see HYDROLOGY.md):
 *   1. H0 = base heights; Hp = H0 + tiny smooth tie-break noise (<= 6 cm) to break grid alignment.
 *   2. Priority-Flood + epsilon (0.05 cm/cell) -> FE: every cell has a strictly descending D8 path
 *      to the padded grid boundary, and Filled = FE - Hp is the fill depth over spill level.
 *   3. D8 steepest descent on FE (strictly decreasing -> acyclic). Flow accumulation (inclusive
 *      upstream cell count) in descending FE order.
 *   4. Lakes: 8-connected components with Filled > LakeMinDepthCm and >= LakeMinCells cells.
 *      Surface = spill level (min FE in the component - epsilon; flat), depth = level - H0,
 *      region id = hash(seed, root cell = argmin FE).
 *   5. Streams / rivers: accumulation >= thresholds. Width / depth grow concavely with accumulation
 *      and saturate quickly; surface target = min(local terrain - freeboard, perpendicular bank
 *      terrain - 25 cm) so the channel is always embedded below its banks. Surfaces are smoothed
 *      downstream-weighted, made monotone (upstream-min pass, downstream backwater pass) and flow
 *      cells whose terrain lies below the backwater level are absorbed as shallow lake arms.
 *      Drops >= 150 cm with slope >= 0.45 over one D8 link become Waterfall.
 *   6. Flow direction = accumulation-weighted blend with upstream directions; speed from slope and
 *      accumulation in 20..250 cm/s.
 *
 * Footprint: a river is a band of variable half-width along the polyline cell-centre -> receiver
 * centre (parabolic U bed, waterline at the band edge); a lake is a bilinear depth field over the
 * hydro grid (shoreline = interpolated depth 8 cm, bed = level - depth - 35 cm + 8 cm). Outside
 * the footprint the carve target rises with BankRise (1.15) until it meets the natural terrain, so
 * carving is purely subtractive: max(baseSdf, carveSdf).
 */

namespace
{
	using ExoNoise::FNoise;

	// ------------------------------------------------------------------ grid & tiling
	constexpr int32 HCell = 32;                     // hydro cells per tile side (8 m each = 256 m)
	constexpr int32 SmallPad = 32;                  // small compute pad (cells, 256 m) -> 96 x 96 grid, 9216 cells (Stage 5.4: wider downstream context for source drop validation)
	constexpr int32 BigPad = 64;                    // big lake pad (cells, 512 m) -> 160 x 160 grid, 25600 cells
	constexpr int32 QPad = 2;                       // stored query ring (cells) around the core
	constexpr int32 SDim = HCell + 2 * QPad;        // 36 x 36 stored cells
	constexpr int32 SCount = SDim * SDim;           // 1296
	constexpr float HCellCm = 800.0f;               // 8 m hydro cell
	constexpr float HCellAreaM2 = 64.0f;
	constexpr double HTileCmD = 25600.0;            // ExoHydrology::TileSizeCm
	constexpr float InfCm = 1000.0f;                // max influence radius of any water cell (footprint + bank)
	constexpr int32 MaxCachedTiles = 96;
	constexpr int32 HBlockCells = 64;               // 512 m height block (64 x 64 8 m cells)
	constexpr int32 HBlockCount = HBlockCells * HBlockCells;
	constexpr int32 MaxCachedHeightBlocks = 128;

	constexpr int32 DX8[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
	constexpr int32 DY8[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
	constexpr float KDist8[8] = { 1.0f, 1.41421356f, 1.0f, 1.41421356f, 1.0f, 1.41421356f, 1.0f, 1.41421356f };

	// ------------------------------------------------------------------ tuning
	constexpr float TieAmpCm = 6.0f;                // smooth tie-break noise amplitude
	constexpr float TieFreq = 1.0f / 1400.0f;       // 1/cm -> 14 m wavelength
	constexpr float FloodEpsilonCm = 0.05f;         // PF+epsilon gradient inside filled depressions

	constexpr float LakeMinDepthCm = 900.0f;        // cells deeper than this count towards LakeMinCells (deep lakes only)
	constexpr int32 LakeMinCells = 24;              // minimum number of cells deeper than LakeMinDepthCm
	constexpr int32 LakeMaxBasinSpan = 60;          // max filled-basin bounding box (cells = 480 m); must stay <= BigPad - 4
	constexpr float LakeMaxDepthCm = 8000.0f;       // safety cap only (80 m); natural basin depth is preserved
	constexpr float LakeShoreCutCm = 8.0f;          // interpolated depth field value at the shoreline
	constexpr float LakeBedOffsetCm = 24.0f;        // extra bed depth carved below the natural basin floor (smooth ramp)
	constexpr float LakeShoreNaturalRampCm = 6.0f;  // D-field ramp over which the natural basin depth is restored
	constexpr float LakeShaveRampCm = 30.0f;        // D-field ramp over which the extra bed offset is applied
	constexpr float LakeSandDepthCm = 90.0f;        // lake bed between CarveBedMinDepthCm and this depth is Sand; deeper is Soil

	constexpr float StreamAcc = 110.0f;              // inclusive upstream cells -> Stream
	constexpr float RiverAcc = 200.0f;              // inclusive upstream cells -> River
	constexpr float RiverAccSat = 100.0f;            // accumulation span above RiverAcc where width/depth saturate
	constexpr float StreamWidthMinCm = 140.0f;
	constexpr float StreamWidthMaxCm = 270.0f;
	constexpr float RiverWidthMinCm = 270.0f;
	constexpr float RiverWidthMaxCm = 620.0f;
	constexpr float StreamDepthMinCm = 20.0f;
	constexpr float StreamDepthMaxCm = 45.0f;
	constexpr float RiverDepthMinCm = 45.0f;
	constexpr float RiverDepthMaxCm = 115.0f;

	constexpr float FreeboardBaseCm = 15.0f;        // river surface target below local terrain
	constexpr float FreeboardPerWidth = 0.025f;
	constexpr float FreeboardMaxCm = 35.0f;
	constexpr float BankMarginCm = 25.0f;           // required natural terrain height above surface at the footprint edge
	constexpr float BankRise = 0.40f;               // gentle carve bank slope (cm/cm, ~22 deg) outside the footprint
	constexpr float InvBankSlope = 0.9284767f;      // 1 / sqrt(1 + BankRise^2)
	constexpr float BankBlendStartCm = 60.0f;       // bank cut starts easing into the natural terrain here ...
	constexpr float BankBlendEndCm = 200.0f;        // ... and has faded out completely at this lateral distance
	constexpr float BankStoneSlope = 0.48f;         // smoothed terrain slope above which channels/banks use Stone
	constexpr float WaterfallDropCm = 120.0f;       // surface drop over one D8 link ...
	constexpr float WaterfallSlopeMin = 0.15f;      // ... and minimum drop / horizontal distance (steep reach cascade)
	constexpr float CarveInactiveMarginCm = 100.0f; // carve target above natural terrain + margin -> no effect
	constexpr float CapillaryCm = 60.0f;            // wetness capillary fringe height
	constexpr float WetnessLateralCm = 300.0f;      // lateral wetness fade distance from water edge

	// Stage 5.2 rivers: source power model. Every headwater cell (a flowing cell with no upstream
	// flowing contributor and no upstream lake) is a baseline source whose power is the runoff of its
	// upstream catchment: PowerM3s = clamp(RainM3sPerCell * Acc[head], Min, Max). Downstream cells
	// inherit the dominant source's power and accumulate the discharge of all merged tributaries.
	constexpr float RainM3sPerCell = 0.0020f;       // m^3/s of runoff per 8 m hydro cell (64 m^2)
	constexpr float MinSourcePowerM3s = 0.05f;
	constexpr float MaxSourcePowerM3s = 25.0f;
	constexpr float MaxDischargeM3s = 1.0e5f;
	// Safe steady surface gradient used to cap source discharge to channel capacity: SlopeCapacity[c] is
	// the largest constant per-cell head drop g such that a linear steady surface from c to its terminus
	// stays within SourceSlopeAllowanceCm of the baseline surface everywhere downstream. The 0.85 factor
	// is a safety margin for the incremental (steps_r/(steps_r+1)) recurrence approximation.
	constexpr float SourceSlopeAllowanceCm = 8.0f;
	constexpr float SourceSlopeSafety = 0.85f;

	// Stage 5.4 rivers: upland-only sources, strictly descending profiles and bank-safe containment.
	constexpr float BankClearanceCm = ExoHydrology::RiverBankClearanceCm;   // bank crests / spill zone >= surface + 1.0 m
	constexpr float CarveBleedMarginCm = 25.0f;      // extra ceiling margin for the bank carve blend / sub-cell terrain dips
	constexpr int32 SpillCells = ExoHydrology::RiverSpillCells;             // spill neighbourhood radius (8 m hydro cells)
	constexpr float MinSourceDropCm = ExoHydrology::RiverMinSourceDropCm;   // source surface >= terminus surface + 15 m
	constexpr float MinStepDropCm = ExoHydrology::RiverMinStepDropCm;       // minimum drop per flow -> flow D8 link
	constexpr float SourceBasinMinFrac = 0.30f;      // source must not be in the lowest 30 % of its local watershed window
	constexpr float AuditBasinMinFrac = 0.25f;       // validation threshold: not in the lowest 25 % of the watershed
	constexpr float SourceHillReliefCm = 300.0f;     // local watershed window must rise >= 3 m above the source (hilltop/ridge)
	constexpr float MaxRiverOffsetCm = 100.0f;       // centreline smoothing offset clamp (keeps the band off ring cells)
	constexpr int32 TermWindowSteps = 108;           // bounded downstream drop window (flow steps)
	constexpr int32 BasinWindowCells = 16;           // local watershed window (+/- cells around a source head)

	// ------------------------------------------------------------------ data
	struct FHydroCell
	{
		float SurfaceZ = -1.0e9f;
		float LevelOrDepth = 0.0f;    // lake: level - H0 (cm). Unused for rivers.
		float DirX = 1.0f;
		float DirY = 0.0f;
		float Speed = 0.0f;           // cm/s
		float Radius = 0.0f;          // river half-width at the cell centre (cm)
		float Depth = 0.0f;           // river nominal centre depth (cm)
		float OffX = 0.0f;            // smoothed centreline offset from the cell centre (cm)
		float OffY = 0.0f;
		float TanX = 1.0f;            // smoothed downstream tangent (unit vector)
		float TanY = 0.0f;
		uint16 RegionId = 0;
		uint8 Type = 0;               // EExoWaterBody
		uint8 BedMaterial = 2;        // EExoMaterial::Sand
		int8 RecDir = -1;             // D8 receiver direction index 0..7, -1 = outlet / no downstream
		uint8 bIsSourceHead = 0;      // Stage 5.2: this flow cell is a headwater source
		// Stage 5.2 river network metadata (flow cells only; zero elsewhere).
		int32 SourceId = 0;           // dominant headwater source id (0 = lake-fed outflow)
		int32 SourceGX = 0;
		int32 SourceGY = 0;
		float SourcePowerM3s = 0.0f;  // power at the dominant source (m^3/s)
		float SourceHeadZcm = 0.0f;   // baseline surface at the source head
		float DischargeM3s = 0.0f;    // accumulated discharge at this cell (m^3/s)
		float HeadDropCm = 0.0f;      // accumulated surface drop from this cell to its terminus (cm)
		float SlopeCapCm = 0.0f;      // safe per-cell steady gradient keeping the downstream reach within +8 cm of baseline
		uint16 TerminusSteps = 1;     // D8 flow links from this cell to its terminus (clamped)
		float UpReliefCm = 0.0f;      // Stage 5.4: local watershed window max terrain - cell terrain at a source head
	};

	struct FHydroTile
	{
		int32 TX = 0;
		int32 TY = 0;
		TArray<FHydroCell> Cells;     // stored SDim x SDim (core + QPad ring), index gi * SDim + gj
	};

	struct FHeightBlock
	{
		TArray<float> H;              // HBlockCells x HBlockCells base heights (cm)
	};

	struct FSeedState
	{
		TSharedPtr<FExoWorldGenerator> Generator;
		FNoise TieNoise;
	};

	// ------------------------------------------------------------------ global caches
	FCriticalSection GSeedLock;
	TMap<uint32, TSharedPtr<FSeedState>> GSeedStates;

	// All caches are keyed by WorldSeed first, so different seeds never share tiles / height blocks.
	FCriticalSection GHeightLock;
	TMap<uint32, TMap<int64, TSharedPtr<FHeightBlock>>> GHeightBlocks;
	TMap<uint32, TMap<int64, uint64>> GHeightStamp;
	TMap<uint32, uint64> GHeightCounter;

	FCriticalSection GTileLock;
	TMap<uint32, TMap<int64, TSharedPtr<FHydroTile>>> GTiles;
	TMap<uint32, TMap<int64, uint64>> GTileStamp;
	TMap<uint32, uint64> GTileCounter;

	FORCEINLINE int64 PackKey(int32 A, int32 B)
	{
		return (static_cast<int64>(static_cast<uint32>(A)) << 32) | static_cast<int64>(static_cast<uint32>(B));
	}

	FORCEINLINE int32 FloorDiv(int32 V, int32 D)
	{
		return V >= 0 ? V / D : -((-V + D - 1) / D);
	}

	FORCEINLINE bool IsFlowType(uint8 T)
	{
		return T == static_cast<uint8>(EExoWaterBody::Stream) || T == static_cast<uint8>(EExoWaterBody::River) || T == static_cast<uint8>(EExoWaterBody::Waterfall);
	}

	FORCEINLINE bool IsWaterType(uint8 T)
	{
		return T != static_cast<uint8>(EExoWaterBody::None) && T != static_cast<uint8>(EExoWaterBody::Underground);
	}

	FORCEINLINE uint16 HashRegion(uint32 Seed, int64 GX, int64 GY, uint32 Salt)
	{
		const uint32 H = FNoise::Hash(Seed, static_cast<uint32>(GX) ^ 0x9E3779B9u, static_cast<uint32>(GY) ^ 0x85EBCA6Bu, Salt);
		uint16 R = static_cast<uint16>(H & 0xFFFFu);
		if (R == 0)
		{
			R = 1;
		}
		return R;
	}

	/** Stage 5.2: stable 31-bit headwater source id (never 0) derived from the head cell position. */
	FORCEINLINE int32 HashSourceId(uint32 Seed, int64 GX, int64 GY)
	{
		const uint32 H = FNoise::Hash(Seed, static_cast<uint32>(GX) ^ 0x53524345u, static_cast<uint32>(GY) ^ 0x11F3A5C7u, 0x52535243u);
		const int32 Id = static_cast<int32>(H & 0x7FFFFFFFu);
		return Id == 0 ? 1 : Id;
	}

	/** Stage 5.2: river-body region id (uint16, never 0) derived from the downstream body anchor. */
	FORCEINLINE uint16 HashRiverRegion(uint32 Seed, uint32 Anchor, uint32 Salt)
	{
		const uint32 H = FNoise::Hash(Seed, Anchor, Salt, 0x52495652u);
		uint16 R = static_cast<uint16>(H & 0xFFFFu);
		return R == 0 ? 1 : R;
	}

	/** Stage 5.2: body anchor for outlet / terminal-pool rivers (rare fallback when no lake is reached). */
	FORCEINLINE uint32 OutletBodyAnchor(uint32 Seed, int64 GX, int64 GY)
	{
		return 0x4F555400u | static_cast<uint32>(HashRegion(Seed, GX, GY, 0x4F55544Cu));
	}

	FORCEINLINE float SmoothStepF(float E0, float E1, float X)
	{
		const float T = FMath::Clamp((X - E0) / (E1 - E0), 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	}

	FORCEINLINE float CellCentreX(int32 GX)
	{
		return static_cast<float>((static_cast<double>(GX) + 0.5) * HCellCm);
	}

	FORCEINLINE float CellCentreY(int32 GY)
	{
		return static_cast<float>((static_cast<double>(GY) + 0.5) * HCellCm);
	}

	TSharedPtr<FSeedState> GetSeedState(uint32 WorldSeed)
	{
		FScopeLock Lock(&GSeedLock);
		if (const TSharedPtr<FSeedState>* Found = GSeedStates.Find(WorldSeed))
		{
			return *Found;
		}
		TSharedPtr<FSeedState> State = MakeShared<FSeedState>();
		State->Generator = MakeShared<FExoWorldGenerator>();
		State->Generator->Initialize(WorldSeed, 32, 100.0f);
		State->TieNoise.Init(FNoise::MixSeed(WorldSeed, 0x48594452u));
		GSeedStates.Add(WorldSeed, State);
		return State;
	}

	// ------------------------------------------------------------------ height block cache (512 m blocks of 8 m samples)
	TSharedPtr<FHeightBlock> GetHeightBlock(uint32 WorldSeed, int32 BX, int32 BY)
	{
		const int64 Key = PackKey(BX, BY);
		{
			FScopeLock Lock(&GHeightLock);
			if (const TMap<int64, TSharedPtr<FHeightBlock>>* BySeed = GHeightBlocks.Find(WorldSeed))
			{
				if (const TSharedPtr<FHeightBlock>* Found = BySeed->Find(Key))
				{
					GHeightStamp.FindOrAdd(WorldSeed).FindOrAdd(Key) = ++GHeightCounter.FindOrAdd(WorldSeed);
					return *Found;
				}
			}
		}
		const TSharedPtr<FSeedState> SeedState = GetSeedState(WorldSeed);
		const FExoWorldGenerator& Gen = *SeedState->Generator;
		TSharedPtr<FHeightBlock> Block = MakeShared<FHeightBlock>();
		Block->H.SetNumUninitialized(HBlockCount);
		for (int32 lx = 0; lx < HBlockCells; ++lx)
		{
			const int32 GX = BX * HBlockCells + lx;
			const float X = CellCentreX(GX);
			for (int32 ly = 0; ly < HBlockCells; ++ly)
			{
				Block->H[lx * HBlockCells + ly] = Gen.GetHeightCm(X, CellCentreY(BY * HBlockCells + ly));
			}
		}
		{
			FScopeLock Lock(&GHeightLock);
			TMap<int64, TSharedPtr<FHeightBlock>>& Blocks = GHeightBlocks.FindOrAdd(WorldSeed);
			TMap<int64, uint64>& Stamps = GHeightStamp.FindOrAdd(WorldSeed);
			uint64& Counter = GHeightCounter.FindOrAdd(WorldSeed);
			if (const TSharedPtr<FHeightBlock>* Found = Blocks.Find(Key))
			{
				Stamps.FindOrAdd(Key) = ++Counter;
				return *Found;
			}
			Blocks.Add(Key, Block);
			Stamps.Add(Key, ++Counter);
			while (Blocks.Num() > MaxCachedHeightBlocks)
			{
				int64 OldKey = 0;
				uint64 OldStamp = MAX_uint64;
				for (const TPair<int64, uint64>& Pair : Stamps)
				{
					if (Pair.Value < OldStamp)
					{
						OldStamp = Pair.Value;
						OldKey = Pair.Key;
					}
				}
				Blocks.Remove(OldKey);
				Stamps.Remove(OldKey);
			}
			return Block;
		}
	}

	// ------------------------------------------------------------------ priority flood
	struct FHeapItem
	{
		float Key;
		int32 Idx;
	};

	struct FHeapCmp
	{
		bool operator()(const FHeapItem& A, const FHeapItem& B) const
		{
			return A.Key != B.Key ? A.Key > B.Key : A.Idx > B.Idx;
		}
	};

	/** Priority-Flood + epsilon: Out[c] = lowest possible spill elevation + epsilon per flooded cell. */
	void PriorityFloodEpsilon(const std::vector<float>& Hp, std::vector<float>& Out, int32 Dim, int32 Count)
	{
		std::vector<uint8> Done(Count, 0);
		Out.resize(Count);
		std::priority_queue<FHeapItem, std::vector<FHeapItem>, FHeapCmp> Heap;
		for (int32 gi = 0; gi < Dim; ++gi)
		{
			for (int32 gj = 0; gj < Dim; ++gj)
			{
				if (gi == 0 || gj == 0 || gi == Dim - 1 || gj == Dim - 1)
				{
					const int32 Idx = gi * Dim + gj;
					Out[Idx] = Hp[Idx];
					Done[Idx] = 1;
					Heap.push({ Hp[Idx], Idx });
				}
			}
		}
		while (!Heap.empty())
		{
			const FHeapItem It = Heap.top();
			Heap.pop();
			const int32 gi = It.Idx / Dim;
			const int32 gj = It.Idx - gi * Dim;
			for (int32 k = 0; k < 8; ++k)
			{
				const int32 ni = gi + DX8[k];
				const int32 nj = gj + DY8[k];
				if (ni < 0 || nj < 0 || ni >= Dim || nj >= Dim)
				{
					continue;
				}
				const int32 n = ni * Dim + nj;
				if (Done[n])
				{
					continue;
				}
				Done[n] = 1;
				const float V = FMath::Max(Hp[n], It.Key + FloodEpsilonCm);
				Out[n] = V;
				Heap.push({ V, n });
			}
		}
	}

	// ------------------------------------------------------------------ tile build
	struct FBuildResult
	{
		TSharedPtr<FHydroTile> Tile;
		bool bSuspicious = false;   // small pass: a border-touching filled basin reaches the core -> big lake pass needed
	};

	/**
	 * Builds one tile on a compute grid of (HCell + 2*Pad)^2 8 m cells.
	 *  - small pass (Pad = SmallPad): fast normal build; only filled basins fully visible in the grid are lakes.
	 *    If a border-touching (untrusted) filled basin reaches the core + query ring, bSuspicious is set.
	 *  - big pass (Pad = BigPad): used for tiles touching large basins; the 512 m pad makes lake levels
	 *    of basins up to LakeMaxBasinSpan cells across seam-safe across all tiles.
	 */
	FBuildResult BuildTileInternal(uint32 WorldSeed, int32 TX, int32 TY, int32 Pad, bool bSmallPass)
	{
		const TSharedPtr<FSeedState> SeedState = GetSeedState(WorldSeed);
		const FExoWorldGenerator& Gen = *SeedState->Generator;
		const FNoise& TieNoise = SeedState->TieNoise;
		const int32 Dim = HCell + 2 * Pad;
		const int32 Count = Dim * Dim;

		TSharedPtr<FHydroTile> Tile = MakeShared<FHydroTile>();
		Tile->TX = TX;
		Tile->TY = TY;
		Tile->Cells.SetNum(SCount);

		const int32 GX0 = TX * HCell - Pad;
		const int32 GY0 = TY * HCell - Pad;
		auto GXOf = [GX0](int32 gi) -> int64 { return static_cast<int64>(GX0 + gi); };
		auto GYOf = [GY0](int32 gj) -> int64 { return static_cast<int64>(GY0 + gj); };
		auto CentreX = [](int32 gi, int32 base) -> float { return CellCentreX(base + gi); };
		auto CentreY = [](int32 gj, int32 base) -> float { return CellCentreY(base + gj); };

		// height blocks covering the compute grid
		const int32 BX0 = FloorDiv(GX0, HBlockCells);
		const int32 BY0 = FloorDiv(GY0, HBlockCells);
		const int32 NBX = FloorDiv(GX0 + Dim - 1, HBlockCells) - BX0 + 1;
		const int32 NBY = FloorDiv(GY0 + Dim - 1, HBlockCells) - BY0 + 1;
		TSharedPtr<FHeightBlock> Blocks[5][5];
		for (int32 by = 0; by < NBY; ++by)
		{
			for (int32 bx = 0; bx < NBX; ++bx)
			{
				Blocks[bx][by] = GetHeightBlock(WorldSeed, BX0 + bx, BY0 + by);
			}
		}
		auto HAt = [&Blocks, GX0, GY0, BX0, BY0](int32 gi, int32 gj) -> float
		{
			const int32 GX = GX0 + gi;
			const int32 GY = GY0 + gj;
			const int32 bx = FloorDiv(GX, HBlockCells) - BX0;
			const int32 by = FloorDiv(GY, HBlockCells) - BY0;
			const int32 lx = GX - (BX0 + bx) * HBlockCells;
			const int32 ly = GY - (BY0 + by) * HBlockCells;
			return Blocks[bx][by]->H[lx * HBlockCells + ly];
		};

		std::vector<float> H0(Count), Hp(Count), FE(Count), Acc(Count), Smax(Count), Sm(Count), Surf(Count, -1.0e9f);
		std::vector<int8> Rec(Count, -1);
		std::vector<int32> RecvIdx(Count, -1);
		std::vector<uint8> IsLake(Count, 0), IsFlow(Count, 0), Seen(Count, 0);
		std::vector<int32> Order(Count);
		std::iota(Order.begin(), Order.end(), 0);
		std::vector<FHydroCell> OutCells(Count);

		auto ForEachNb = [Dim](int32 gi, int32 gj, auto&& Fn)
		{
			for (int32 k = 0; k < 8; ++k)
			{
				const int32 ni = gi + DX8[k];
				const int32 nj = gj + DY8[k];
				if (ni >= 0 && nj >= 0 && ni < Dim && nj < Dim)
				{
					Fn(ni * Dim + nj, k);
				}
			}
		};

		// 1) heights + smooth tie-break noise
		for (int32 gi = 0; gi < Dim; ++gi)
		{
			for (int32 gj = 0; gj < Dim; ++gj)
			{
				const int32 c = gi * Dim + gj;
				H0[c] = HAt(gi, gj);
				const float Tn = TieNoise.Noise2D(CentreX(gi, GX0) * TieFreq + 17.3f, CentreY(gj, GY0) * TieFreq - 9.7f);
				Hp[c] = H0[c] + TieAmpCm * Tn;
			}
		}

		// 2) Priority-Flood + epsilon -> FE
		PriorityFloodEpsilon(Hp, FE, Dim, Count);

		// 3) D8 steepest descent on FE. Boundary cells may still drain inward (open boundary).
		for (int32 gi = 0; gi < Dim; ++gi)
		{
			for (int32 gj = 0; gj < Dim; ++gj)
			{
				const int32 c = gi * Dim + gj;
				float BestSlope = 0.0f;
				int32 BestK = -1;
				for (int32 k = 0; k < 8; ++k)
				{
					const int32 ni = gi + DX8[k];
					const int32 nj = gj + DY8[k];
					if (ni < 0 || nj < 0 || ni >= Dim || nj >= Dim)
					{
						continue;
					}
					const int32 n = ni * Dim + nj;
					const float Slope = (FE[n] - FE[c]) / KDist8[k];
					if (Slope < BestSlope)
					{
						BestSlope = Slope;
						BestK = k;
					}
				}
				Rec[c] = static_cast<int8>(BestK);
				if (BestK >= 0)
				{
					RecvIdx[c] = (gi + DX8[BestK]) * Dim + (gj + DY8[BestK]);
				}
			}
		}

		// 4) topological order: descending FE (upstream -> downstream)
		std::sort(Order.begin(), Order.end(), [&FE](int32 A, int32 B)
		{
			return FE[A] != FE[B] ? FE[A] > FE[B] : A < B;
		});

		// 5) flow accumulation (inclusive cell count)
		std::fill(Acc.begin(), Acc.end(), 1.0f);
		for (int32 oi = 0; oi < Count; ++oi)
		{
			const int32 c = Order[oi];
			if (RecvIdx[c] >= 0)
			{
				Acc[RecvIdx[c]] += Acc[c];
			}
		}

		// 6) lakes: 8-connected filled basins (FE - Hp > 0.5 cm). A basin becomes a lake when it is
		// fully visible in this compute grid (does not touch the grid border -> its spill level is a
		// property of the terrain inside the grid and identical in every larger grid), its bounding box
		// spans at most LakeMaxBasinSpan cells, it has >= LakeMinCells cells deeper than LakeMinDepthCm,
		// and its deepest point is at most LakeMaxDepthCm (high safety cap only). All cells of an
		// accepted basin (depth > 0) become Lake cells so the bilinear depth field reaches the natural
		// shoreline at the basin rim. In the small pass a border-touching (untrusted) basin that reaches
		// the core + query ring flags the tile for the big lake pass.
		bool bSuspicious = false;
		{
			const int32 CoreLo = Pad - QPad;
			const int32 CoreHi = Pad + HCell + QPad - 1;
			std::vector<int32> Stack;
			std::vector<int32> Comp;
			for (int32 Start = 0; Start < Count; ++Start)
			{
				if (Seen[Start] || (FE[Start] - Hp[Start]) <= 0.5f)
				{
					continue;
				}
				Stack.clear();
				Comp.clear();
				Seen[Start] = 1;
				Stack.push_back(Start);
				int32 MinGi = Dim, MaxGi = -1, MinGj = Dim, MaxGj = -1;
				bool bInTrustZone = false;
				while (!Stack.empty())
				{
					const int32 c = Stack.back();
					Stack.pop_back();
					Comp.push_back(c);
					const int32 gi = c / Dim;
					const int32 gj = c - gi * Dim;
					MinGi = FMath::Min(MinGi, gi);
					MaxGi = FMath::Max(MaxGi, gi);
					MinGj = FMath::Min(MinGj, gj);
					MaxGj = FMath::Max(MaxGj, gj);
					if (gi >= CoreLo && gi <= CoreHi && gj >= CoreLo && gj <= CoreHi)
					{
						bInTrustZone = true;
					}
					ForEachNb(gi, gj, [&](int32 n, int32)
					{
						if (!Seen[n] && (FE[n] - Hp[n]) > 0.5f)
						{
							Seen[n] = 1;
							Stack.push_back(n);
						}
					});
				}
				const bool bTouchesBorder = (MinGi <= 0 || MinGj <= 0 || MaxGi >= Dim - 1 || MaxGj >= Dim - 1);
				if (bTouchesBorder)
				{
					if (bSmallPass && bInTrustZone)
					{
						bSuspicious = true;   // may be part of a large lake -> rebuild with the big pad
					}
					continue;                 // untrusted: level / extent depend on terrain outside this grid
				}
				if (MaxGi - MinGi + 1 > LakeMaxBasinSpan || MaxGj - MinGj + 1 > LakeMaxBasinSpan)
				{
					continue;                 // too large for seam-safe lake levels (safety cap)
				}
				float MinFe = FE[Comp[0]];
				int32 Root = Comp[0];
				for (int32 c : Comp)
				{
					if (FE[c] < MinFe || (FE[c] == MinFe && c < Root))
					{
						MinFe = FE[c];
						Root = c;
					}
				}
				const float Level = MinFe - FloodEpsilonCm;
				int32 DeepCells = 0;
				float MinH0 = H0[Comp[0]];
				for (int32 c : Comp)
				{
					if (Level - H0[c] > LakeMinDepthCm)
					{
						++DeepCells;
					}
					MinH0 = FMath::Min(MinH0, H0[c]);
				}
				if (DeepCells < LakeMinCells || (Level - MinH0) > LakeMaxDepthCm)
				{
					continue;   // too shallow / too few deep cells, or above the 80 m safety cap
				}
				const uint16 Rid = HashRegion(WorldSeed, GXOf(Root / Dim), GYOf(Root - (Root / Dim) * Dim), 0x4C414B45u);
				for (int32 c : Comp)
				{
					const float Depth = FMath::Max(0.5f, Level - H0[c]);
					IsLake[c] = 1;
					Surf[c] = Level;
					FHydroCell& Cell = OutCells[c];
					Cell.Type = static_cast<uint8>(EExoWaterBody::Lake);
					Cell.SurfaceZ = Level;
					Cell.LevelOrDepth = Depth;
					Cell.Depth = Depth;
					Cell.DirX = 1.0f;
					Cell.DirY = 0.0f;
					Cell.Speed = 0.0f;
					Cell.Radius = 0.0f;
					Cell.RegionId = Rid;
					Cell.BedMaterial = static_cast<uint8>(EExoMaterial::Soil);   // deep lake bed; Sand ring is chosen per column in the query
				}
			}
		}
		// 7) Stage 5.4: raw flow candidates (accumulation thresholds, width/depth, D8 flow direction).
		std::vector<uint8> IsLake2(Count, 0), Absorbed(Count, 0), FromBorder(Count, 0);
		std::vector<float> LakeLvl(Count, 0.0f), SCeil(Count, -1.0e9f), EdgeMinCm(Count, 1.0e30f);
		std::vector<uint32> BodyAnchor(Count, 0u);
		for (int32 c = 0; c < Count; ++c)
		{
			if (IsLake[c])
			{
				IsLake2[c] = 1;
				LakeLvl[c] = Surf[c];
			}
		}
		for (int32 gi = 0; gi < Dim; ++gi)
		{
			for (int32 gj = 0; gj < Dim; ++gj)
			{
				const int32 c = gi * Dim + gj;
				if (IsLake[c] || Acc[c] < StreamAcc)
				{
					continue;
				}
				const float A = Acc[c];
				float W, D;
				if (A < RiverAcc)
				{
					const float t = FMath::Clamp((A - StreamAcc) / (RiverAcc - StreamAcc), 0.0f, 1.0f);
					W = StreamWidthMinCm + (StreamWidthMaxCm - StreamWidthMinCm) * t;
					D = StreamDepthMinCm + (StreamDepthMaxCm - StreamDepthMinCm) * t;
				}
				else
				{
					const float t = FMath::Clamp((A - RiverAcc) / RiverAccSat, 0.0f, 1.0f);
					W = RiverWidthMinCm + (RiverWidthMaxCm - RiverWidthMinCm) * FMath::Pow(t, 0.65f);
					D = RiverDepthMinCm + (RiverDepthMaxCm - RiverDepthMinCm) * FMath::Pow(t, 0.55f);
				}
				FHydroCell& Cell = OutCells[c];
				Cell.Type = static_cast<uint8>(A < RiverAcc ? EExoWaterBody::Stream : EExoWaterBody::River);
				Cell.Radius = 0.5f * W;
				Cell.Depth = D;

				// Flow direction towards the D8 receiver (or steepest neighbour for outlets).
				float Dx = 1.0f, Dy = 0.0f;
				if (Rec[c] >= 0)
				{
					Dx = static_cast<float>(DX8[Rec[c]]) / KDist8[Rec[c]];
					Dy = static_cast<float>(DY8[Rec[c]]) / KDist8[Rec[c]];
				}
				else
				{
					float Best = 1.0e30f;
					for (int32 k = 0; k < 8; ++k)
					{
						const int32 ni = gi + DX8[k];
						const int32 nj = gj + DY8[k];
						if (ni < 0 || nj < 0 || ni >= Dim || nj >= Dim)
						{
							continue;
						}
						const float V = (Hp[ni * Dim + nj] - Hp[c]) / KDist8[k];
						if (V < Best)
						{
							Best = V;
							Dx = static_cast<float>(DX8[k]) / KDist8[k];
							Dy = static_cast<float>(DY8[k]) / KDist8[k];
						}
					}
				}
				Cell.DirX = Dx;
				Cell.DirY = Dy;
				IsFlow[c] = 1;

				// Sub-cell safety: the 8 m cell-centre samples can miss a steep bank inside the cell (or
				// at the footprint edge). Sample the natural terrain once per flow cell in 8 directions at
				// the footprint edge plus the bank blend zone (R+130 / R+340 cm); the surface ceiling then
				// also sits below the continuous terrain at the true waterline / bank.
				{
					const float Cx = CentreX(gi, GX0);
					const float Cy = CentreY(gj, GY0);
					const float R = Cell.Radius;
					float Em = 1.0e30f;
					for (int32 k = 0; k < 8; ++k)
					{
						const float Ux = static_cast<float>(DX8[k]) / KDist8[k];
						const float Uy = static_cast<float>(DY8[k]) / KDist8[k];
						Em = FMath::Min(Em, Gen.GetHeightCm(Cx + Ux * (R + 130.0f), Cy + Uy * (R + 130.0f)));
						Em = FMath::Min(Em, Gen.GetHeightCm(Cx + Ux * (R + 340.0f), Cy + Uy * (R + 340.0f)));
					}
					EdgeMinCm[c] = Em;
				}
			}
		}

		// 8) Stage 5.4: bank / spill-safe surface ceiling. The water surface of a flowing cell must sit
		//    at least BankClearance (+ carve bleed margin) below the natural terrain of EVERY non-lake
		//    cell in its +/- SpillCells (16 m) neighbourhood. Enforcement is purely subtractive: where
		//    the surrounding lowland is flat or low the whole channel is simply cut deeper.
		auto ComputeSCeil = [&](int32 gi, int32 gj) -> float
		{
			float M = 1.0e30f;
			for (int32 di = -SpillCells; di <= SpillCells; ++di)
			{
				const int32 ni = gi + di;
				if (ni < 0 || ni >= Dim) { continue; }
				for (int32 dj = -SpillCells; dj <= SpillCells; ++dj)
				{
					const int32 nj = gj + dj;
					if (nj < 0 || nj >= Dim) { continue; }
					const int32 n = ni * Dim + nj;
					if (IsLake2[n]) { continue; }
					M = FMath::Min(M, H0[n]);
				}
			}
			if (M > 1.0e29f)
			{
				M = H0[gi * Dim + gj];
			}
			M = FMath::Min(M, EdgeMinCm[gi * Dim + gj]);
			return M - (BankClearanceCm + CarveBleedMarginCm);
		};
		auto AbsorbIntoLake = [&](int32 c, float Level)
		{
			IsFlow[c] = 0;
			IsLake[c] = 1;
			IsLake2[c] = 1;
			Absorbed[c] = 1;
			LakeLvl[c] = Level;
			Surf[c] = Level;
			FHydroCell& Cell = OutCells[c];
			const float Depth = FMath::Max(0.5f, Level - H0[c]);
			Cell.Type = static_cast<uint8>(EExoWaterBody::Lake);
			Cell.SurfaceZ = Level;
			Cell.LevelOrDepth = Depth;
			Cell.Depth = Depth;
			Cell.DirX = 1.0f;
			Cell.DirY = 0.0f;
			Cell.Speed = 0.0f;
			Cell.Radius = 0.0f;
			Cell.RegionId = 0;   // inherited from the receiver lake below
			Cell.BedMaterial = static_cast<uint8>(Depth < 120.0f ? EExoMaterial::Soil : EExoMaterial::Sand);
		};

		// 8a) Lake arms: a flow cell that cannot hold a surface at/above the downstream lake level
		//     inside its banks is absorbed into the lake (flat arm, shallow shore profile) and excluded
		//     from the spill-neighbourhood ceiling of the remaining river cells. Iterated to a fixed
		//     point: the arm grows upstream until the valley walls can host the river again.
		for (int32 Iter = 0; Iter < 48; ++Iter)
		{
			for (int32 gi = 0; gi < Dim; ++gi)
			{
				for (int32 gj = 0; gj < Dim; ++gj)
				{
					const int32 c = gi * Dim + gj;
					if (IsFlow[c])
					{
						SCeil[c] = ComputeSCeil(gi, gj);
					}
				}
			}
			// Strictly descending ceiling: Smax[c] <= Smax[upstream] - MinStepDrop (upstream first).
			for (int32 oi = 0; oi < Count; ++oi)
			{
				const int32 c = Order[oi];
				if (!IsFlow[c])
				{
					continue;
				}
				const int32 gi = c / Dim;
				const int32 gj = c - gi * Dim;
				float Cap = SCeil[c];
				ForEachNb(gi, gj, [&](int32 n, int32)
				{
					if (IsFlow[n] && RecvIdx[n] == c)
					{
						Cap = FMath::Min(Cap, Smax[n] - MinStepDropCm);
					}
				});
				Smax[c] = Cap;
			}
			bool bChanged = false;
			for (int32 oi = Count - 1; oi >= 0; --oi)
			{
				const int32 c = Order[oi];
				if (!IsFlow[c])
				{
					continue;
				}
				const int32 r = RecvIdx[c];
				if (r >= 0 && IsLake2[r])
				{
					const float L = LakeLvl[r];
					if (Smax[c] < L - 0.01f)
					{
						AbsorbIntoLake(c, L);
						bChanged = true;
					}
				}
			}
			if (!bChanged)
			{
				break;
			}
		}

		// 9) Stage 5.4: final strictly descending surface (downstream first):
		//    S = clamp(0.65*Smax + 0.35*downstream, [downstream + MinStepDrop | lake level], Smax).
		//    Every flow->flow link keeps >= MinStepDropCm, river->lake links keep S >= lake level,
		//    and every surface stays <= Smax <= SCeil (bank / spill clearance).
		for (int32 oi = Count - 1; oi >= 0; --oi)
		{
			const int32 c = Order[oi];
			if (!IsFlow[c])
			{
				continue;
			}
			const int32 r = RecvIdx[c];
			const bool bLakeRecv = (r >= 0 && IsLake2[r]);
			const bool bFlowRecv = (r >= 0 && IsFlow[r]);
			if (!bLakeRecv && !bFlowRecv)
			{
				Surf[c] = Smax[c];
				OutCells[c].SurfaceZ = Smax[c];
				continue;
			}
			const float DownS = bLakeRecv ? LakeLvl[r] : Surf[r];
			const float FloorS = bLakeRecv ? DownS : DownS + MinStepDropCm;
			const float Base = 0.65f * Smax[c] + 0.35f * DownS;
			float S = FMath::Max(Base, FloorS);
			S = FMath::Min(S, Smax[c]);
			S = FMath::Max(S, FloorS);
			Surf[c] = S;
			OutCells[c].SurfaceZ = S;
		}

		// 10) Lake-arm ids (downstream first): absorbed arms inherit the receiver lake's RegionId.
		for (int32 oi = Count - 1; oi >= 0; --oi)
		{
			const int32 c = Order[oi];
			if (Absorbed[c] && OutCells[c].RegionId == 0)
			{
				const int32 r = RecvIdx[c];
				if (r >= 0 && IsLake2[r])
				{
					OutCells[c].RegionId = OutCells[r].RegionId;
				}
			}
		}
		// 10b) Bounded local watershed helpers (Stage 5.4): source qualification only looks within
		//      +/- BasinWindowCells (local elevation percentile + local relief) or TermWindowSteps
		//      downstream (drop window), clamped to the tile compute grid.
		auto LocalWindowStats = [&](int32 gi, int32 gj, float& OutMaxH) -> float
		{
			const float H = H0[gi * Dim + gj];
			int32 Below = 0, Total = 0;
			float Mx = H;
			for (int32 dj = -BasinWindowCells; dj <= BasinWindowCells; ++dj)
			{
				const int32 nj = gj + dj;
				if (nj < 0 || nj >= Dim) { continue; }
				for (int32 di = -BasinWindowCells; di <= BasinWindowCells; ++di)
				{
					const int32 ni = gi + di;
					if (ni < 0 || ni >= Dim) { continue; }
					const float Hn = H0[ni * Dim + nj];
					++Total;
					if (Hn < H - 1.0f) { ++Below; }
					Mx = FMath::Max(Mx, Hn);
				}
			}
			OutMaxH = Mx;
			return Total > 0 ? static_cast<float>(Below) / static_cast<float>(Total) : 0.0f;
		};
		auto WindowDrop = [&](int32 c, bool& bOutHitLake) -> float
		{
			float TermL = Surf[c];
			int32 x = c;
			bOutHitLake = false;
			for (int32 s = 0; s < TermWindowSteps; ++s)
			{
				const int32 rr = RecvIdx[x];
				if (rr < 0)
				{
					break;
				}
				if (IsLake2[rr])
				{
					TermL = LakeLvl[rr];
					bOutHitLake = true;
					break;
				}
				x = rr;
				TermL = Surf[x];
			}
			return Surf[c] - TermL;
		};
		// Upstream-first: does the D8 catchment of this cell include a compute-grid border cell
		// (i.e. the water comes from outside this tile grid -> externally fed, not a true source head)?
		for (int32 oi = 0; oi < Count; ++oi)
		{
			const int32 c = Order[oi];
			const int32 gi = c / Dim;
			const int32 gj = c - gi * Dim;
			uint8 Fb = (gi == 0 || gj == 0 || gi == Dim - 1 || gj == Dim - 1) ? 1 : 0;
			ForEachNb(gi, gj, [&](int32 n, int32)
			{
				if (RecvIdx[n] == c && FromBorder[n])
				{
					Fb = 1;
				}
			});
			FromBorder[c] = Fb;
		}

		// 11) Stage 5.4: upland-only sources + branch trimming (upstream first).
		//     A flow cell is a source head only when it has no upstream flowing cell and no upstream
		//     lake, is not filled, is not adjacent to a lake, drops >= MinSourceDropCm within the
		//     downstream drop window (or to the lake it enters), sits above the lowest quarter of its
		//     local watershed window and has >= SourceHillReliefCm of higher ground in that window.
		//     Headless flow cells whose catchment comes from outside the tile grid (FromBorder) are
		//     treated as externally fed (synthetic source id, not listed as a baseline source) and
		//     never validated or demoted. An invalid true head is demoted and the downstream cells are
		//     re-evaluated (trimmed) until the reach merges into a supported river or reaches a lake.
		for (int32 oi = 0; oi < Count; ++oi)
		{
			const int32 c = Order[oi];
			if (!IsFlow[c])
			{
				continue;
			}
			const int32 gi = c / Dim;
			const int32 gj = c - gi * Dim;
			int32 BestUp = -1;
			float BestAcc = -1.0f;
			bool bUpstreamLake = false;
			ForEachNb(gi, gj, [&](int32 n, int32)
			{
				if (RecvIdx[n] != c)
				{
					return;
				}
				if (IsFlow[n])
				{
					if (Acc[n] > BestAcc || (Acc[n] == BestAcc && (BestUp < 0 || n < BestUp)))
					{
						BestAcc = Acc[n];
						BestUp = n;
					}
				}
				else if (IsLake2[n])
				{
					bUpstreamLake = true;
				}
			});
			FHydroCell& Cell = OutCells[c];
			Cell.DischargeM3s = FMath::Clamp(RainM3sPerCell * Acc[c], 0.0f, MaxDischargeM3s);
			if (BestUp >= 0)
			{
				const FHydroCell& Up = OutCells[BestUp];
				Cell.SourceId = Up.SourceId;
				Cell.SourceGX = Up.SourceGX;
				Cell.SourceGY = Up.SourceGY;
				Cell.SourcePowerM3s = Up.SourcePowerM3s;
				Cell.SourceHeadZcm = Up.SourceHeadZcm;
				Cell.bIsSourceHead = 0;
			}
			else if (bUpstreamLake)
			{
				// Lake outflow: fed by the lake, not a headwater source.
				Cell.SourceId = 0;
				Cell.SourceGX = static_cast<int32>(GXOf(gi));
				Cell.SourceGY = static_cast<int32>(GYOf(gj));
				Cell.SourcePowerM3s = FMath::Clamp(RainM3sPerCell * Acc[c], MinSourcePowerM3s, MaxSourcePowerM3s);
				Cell.SourceHeadZcm = Surf[c];
				Cell.bIsSourceHead = 0;
			}
			else if (FromBorder[c] != 0)
			{
				// Externally fed flow (river entering from outside this tile grid): supported, never
				// validated or demoted; synthetic source id, not listed as a baseline source head.
				Cell.SourceId = HashSourceId(WorldSeed, GXOf(gi), GYOf(gj));
				Cell.SourceGX = static_cast<int32>(GXOf(gi));
				Cell.SourceGY = static_cast<int32>(GYOf(gj));
				Cell.SourcePowerM3s = FMath::Clamp(RainM3sPerCell * Acc[c], MinSourcePowerM3s, MaxSourcePowerM3s);
				Cell.SourceHeadZcm = Surf[c];
				Cell.bIsSourceHead = 0;
			}
			else
			{
				bool bLakeTerm = false;
				const float DropToTerm = WindowDrop(c, bLakeTerm);
				// Drop to the tile compute-grid terminus: the lake the reach enters within the grid, or the
				// grid-exit cell where it leaves the grid (the surface keeps descending beyond, so the true
				// drop to the final lake/outlet is at least this value).
				const bool bDropOk = DropToTerm >= MinSourceDropCm;
				const bool bFilled = (FE[c] - Hp[c]) > 0.5f;
				bool bAdjLake = false;
				for (int32 k = 0; k < 8 && !bAdjLake; ++k)
				{
					const int32 ni = gi + DX8[k];
					const int32 nj = gj + DY8[k];
					if (ni >= 0 && nj >= 0 && ni < Dim && nj < Dim && IsLake2[ni * Dim + nj])
					{
						bAdjLake = true;
					}
				}
				float LocalMax = H0[c];
				const float BasinFrac = LocalWindowStats(gi, gj, LocalMax);
				const float Relief = LocalMax - H0[c];
				const bool bValid = bDropOk && !bFilled && !bAdjLake
					&& BasinFrac >= SourceBasinMinFrac && Relief >= SourceHillReliefCm;
				if (bValid)
				{
					Cell.SourceId = HashSourceId(WorldSeed, GXOf(gi), GYOf(gj));
					Cell.SourceGX = static_cast<int32>(GXOf(gi));
					Cell.SourceGY = static_cast<int32>(GYOf(gj));
					Cell.SourcePowerM3s = FMath::Clamp(RainM3sPerCell * Acc[c], MinSourcePowerM3s, MaxSourcePowerM3s);
					Cell.SourceHeadZcm = Surf[c];
					Cell.bIsSourceHead = 1;
					Cell.UpReliefCm = Relief;
				}
				else
				{
					// Degenerate lowland / flat / short reach: demote this cell; downstream cells
					// re-evaluate and are trimmed too until a supported river or a lake is reached.
					IsFlow[c] = 0;
					Cell.Type = static_cast<uint8>(EExoWaterBody::None);
					Cell.SurfaceZ = -1.0e9f;
					Cell.Radius = 0.0f;
					Cell.Depth = 0.0f;
					Cell.Speed = 0.0f;
					Cell.SourceId = 0;
					Cell.SourceGX = 0;
					Cell.SourceGY = 0;
					Cell.SourcePowerM3s = 0.0f;
					Cell.SourceHeadZcm = 0.0f;
					Cell.bIsSourceHead = 0;
					Cell.DischargeM3s = 0.0f;
					Cell.RegionId = 0;
				}
			}
		}

		// 12) flow direction (upstream-first blend)
		for (int32 oi = 0; oi < Count; ++oi)
		{
			const int32 c = Order[oi];
			if (!IsFlow[c])
			{
				continue;
			}
			const int32 gi = c / Dim;
			const int32 gj = c - gi * Dim;
			FHydroCell& Cell = OutCells[c];
			float Ax = 0.0f, Ay = 0.0f;
			if (RecvIdx[c] >= 0)
			{
				Ax = Cell.DirX * Acc[c];
				Ay = Cell.DirY * Acc[c];
			}
			else
			{
				Ax = Acc[c];
				Ay = 0.0f;
			}
			ForEachNb(gi, gj, [&](int32 n, int32)
			{
				if (IsFlow[n] && RecvIdx[n] == c)
				{
					Ax += 0.5f * Acc[n] * OutCells[n].DirX;
					Ay += 0.5f * Acc[n] * OutCells[n].DirY;
				}
			});
			const float Len = FMath::Sqrt(Ax * Ax + Ay * Ay);
			if (Len > 1.0e-6f)
			{
				Cell.DirX = Ax / Len;
				Cell.DirY = Ay / Len;
			}
			else
			{
				Cell.DirX = 1.0f;
				Cell.DirY = 0.0f;
			}
		}

		// 12b) River bodies anchored on the downstream terminus (lake id or grid-exit outlet),
		//      accumulated drop / steps / safe source slope capacity (downstream first).
		for (int32 oi = Count - 1; oi >= 0; --oi)
		{
			const int32 c = Order[oi];
			if (!IsFlow[c])
			{
				continue;
			}
			const int32 gi = c / Dim;
			const int32 gj = c - gi * Dim;
			const int32 r = RecvIdx[c];
			uint32 Anchor = 0u;
			float Drop = 0.0f;
			uint16 Steps = 1;
			if (r >= 0 && IsLake2[r])
			{
				Anchor = 0x4C4B0000u | static_cast<uint32>(OutCells[r].RegionId);
				Drop = FMath::Max(0.0f, Surf[c] - LakeLvl[r]);
			}
			else if (r >= 0 && IsFlow[r] && BodyAnchor[r] != 0u)
			{
				Anchor = BodyAnchor[r];
				Drop = FMath::Max(0.0f, Surf[c] - Surf[r]) + OutCells[r].HeadDropCm;
				Steps = static_cast<uint16>(FMath::Min(65535, static_cast<int32>(OutCells[r].TerminusSteps) + 1));
			}
			else
			{
				Anchor = OutletBodyAnchor(WorldSeed, GXOf(gi), GYOf(gj));
			}
			BodyAnchor[c] = Anchor;
			OutCells[c].RegionId = HashRiverRegion(WorldSeed, Anchor, 0x52495652u);
			OutCells[c].HeadDropCm = Drop;
			OutCells[c].TerminusSteps = Steps;
			const float SelfSafe = FMath::Max(0.0f, (Drop + SourceSlopeAllowanceCm) / static_cast<float>(FMath::Max(1, static_cast<int32>(Steps)))) * SourceSlopeSafety;
			float SafeCap = SelfSafe;
			if (r >= 0 && IsFlow[r] && BodyAnchor[r] != 0u)
			{
				SafeCap = FMath::Min(SelfSafe, OutCells[r].SlopeCapCm);
			}
			OutCells[c].SlopeCapCm = FMath::Max(0.0f, SafeCap);
		}

		// 13) flow type (stream / river / waterfall), speed, bed material, receiver direction
		for (int32 c = 0; c < Count; ++c)
		{
			OutCells[c].RecDir = Rec[c];
			if (!IsFlow[c])
			{
				continue;
			}
			FHydroCell& Cell = OutCells[c];
			const int32 gi = c / Dim;
			const int32 gj = c - gi * Dim;
			const int32 r = RecvIdx[c];
			Cell.Type = static_cast<uint8>(Acc[c] < RiverAcc ? EExoWaterBody::Stream : EExoWaterBody::River);
			float Drop = 0.0f;
			float Slope = 0.0f;
			if (r >= 0 && (IsLake2[r] || IsFlow[r]))
			{
				const float DownS = IsLake2[r] ? LakeLvl[r] : Surf[r];
				const float DistCm = HCellCm * KDist8[Rec[c]];
				Drop = FMath::Max(0.0f, Surf[c] - DownS);
				Slope = Drop / DistCm;
				if (Drop >= WaterfallDropCm && Slope >= WaterfallSlopeMin)
				{
					Cell.Type = static_cast<uint8>(EExoWaterBody::Waterfall);
				}
			}
			float Speed = 20.0f + 650.0f * FMath::Sqrt(Slope) + 9.0f * std::log(1.0f + Acc[c]);
			if (Cell.Type == static_cast<uint8>(EExoWaterBody::Waterfall))
			{
				Speed += 60.0f;
			}
			Cell.Speed = FMath::Clamp(Speed, 20.0f, 250.0f);
			Cell.SurfaceZ = Surf[c];

			// Bed/bank material from a spatially smoothed terrain gradient (5x5 neighbourhood of H0),
			// so sand/stone selection changes over tens of metres and never alternates per sample.
			float SlopeSum = 0.0f;
			int32 SlopeCount = 0;
			for (int32 dj = -2; dj <= 2; ++dj)
			{
				for (int32 di = -2; di <= 2; ++di)
				{
					const int32 qi = FMath::Clamp(gi + di, 1, Dim - 2);
					const int32 qj = FMath::Clamp(gj + dj, 1, Dim - 2);
					const float Sx = (H0[(qi + 1) * Dim + qj] - H0[(qi - 1) * Dim + qj]) / (2.0f * HCellCm);
					const float Sy = (H0[qi * Dim + (qj + 1)] - H0[qi * Dim + (qj - 1)]) / (2.0f * HCellCm);
					SlopeSum += FMath::Sqrt(Sx * Sx + Sy * Sy);
					++SlopeCount;
				}
			}
			const float SmoothSlope = SlopeSum / static_cast<float>(SlopeCount);
			Cell.BedMaterial = static_cast<uint8>(SmoothSlope > BankStoneSlope ? EExoMaterial::Stone : EExoMaterial::Sand);
		}

		// 13b) smooth river centreline (Laplacian smoothing over the flow graph) + downstream tangents.
		// The smoothed curve (stored as per-cell offset + tangent and evaluated as cubic Hermite segments)
		// removes the 8 m D8 zigzag so banks and waterlines are smooth curves instead of staircases.
		// The offset is clamped (MaxRiverOffsetCm) so the band always stays well clear of the 8 m ring
		// cells that the bank-safety guarantee is evaluated on.
		{
			std::vector<float> Qx(Count), Qy(Count), Qx2(Count), Qy2(Count);
			for (int32 gi = 0; gi < Dim; ++gi)
			{
				for (int32 gj = 0; gj < Dim; ++gj)
				{
					const int32 c = gi * Dim + gj;
					Qx[c] = CentreX(gi, GX0);
					Qy[c] = CentreY(gj, GY0);
				}
			}
			for (int32 It = 0; It < 5; ++It)
			{
				for (int32 gi = 0; gi < Dim; ++gi)
				{
					for (int32 gj = 0; gj < Dim; ++gj)
					{
						const int32 c = gi * Dim + gj;
						if (!IsFlow[c])
						{
							Qx2[c] = Qx[c];
							Qy2[c] = Qy[c];
							continue;
						}
						float Sx = Qx[c];
						float Sy = Qy[c];
						float W = 1.0f;
						const int32 r = RecvIdx[c];
						if (r >= 0 && IsFlow[r])
						{
							Sx += Qx[r];
							Sy += Qy[r];
							W += 1.0f;
						}
						ForEachNb(gi, gj, [&](int32 n, int32)
						{
							if (IsFlow[n] && RecvIdx[n] == c)
							{
								Sx += Qx[n];
								Sy += Qy[n];
								W += 1.0f;
							}
						});
						Qx2[c] = Sx / W;
						Qy2[c] = Sy / W;
					}
				}
				Qx.swap(Qx2);
				Qy.swap(Qy2);
			}
			for (int32 gi = 0; gi < Dim; ++gi)
			{
				for (int32 gj = 0; gj < Dim; ++gj)
				{
					const int32 c = gi * Dim + gj;
					FHydroCell& Cell = OutCells[c];
					if (!IsFlow[c])
					{
						Cell.OffX = 0.0f;
						Cell.OffY = 0.0f;
						continue;
					}
					Cell.OffX = Qx[c] - CentreX(gi, GX0);
					Cell.OffY = Qy[c] - CentreY(gj, GY0);
					const float OffLen2 = Cell.OffX * Cell.OffX + Cell.OffY * Cell.OffY;
					if (OffLen2 > MaxRiverOffsetCm * MaxRiverOffsetCm)
					{
						const float Sc = MaxRiverOffsetCm / FMath::Sqrt(OffLen2);
						Cell.OffX *= Sc;
						Cell.OffY *= Sc;
					}
					float Tx = 0.0f, Ty = 0.0f;
					const int32 r = RecvIdx[c];
					if (r >= 0 && IsFlow[r])
					{
						Tx += Qx[r] - Qx[c];
						Ty += Qy[r] - Qy[c];
					}
					else
					{
						Tx += Cell.DirX;
						Ty += Cell.DirY;
					}
					ForEachNb(gi, gj, [&](int32 n, int32)
					{
						if (IsFlow[n] && RecvIdx[n] == c)
						{
							Tx += 0.45f * (Qx[c] - Qx[n]);
							Ty += 0.45f * (Qy[c] - Qy[n]);
						}
					});
					const float Len = FMath::Sqrt(Tx * Tx + Ty * Ty);
					if (Len > 1.0e-4f)
					{
						Cell.TanX = Tx / Len;
						Cell.TanY = Ty / Len;
					}
					else
					{
						Cell.TanX = Cell.DirX;
						Cell.TanY = Cell.DirY;
					}
				}
			}
		}
		// 14) store core + QPad query ring
		FHydroCell* const Dst = Tile->Cells.GetData();
		for (int32 si = 0; si < SDim; ++si)
		{
			const int32 gi = si - QPad + Pad;
			for (int32 sj = 0; sj < SDim; ++sj)
			{
				const int32 gj = sj - QPad + Pad;
				Dst[si * SDim + sj] = OutCells[gi * Dim + gj];
			}
		}
		FBuildResult Result;
		Result.Tile = Tile;
		Result.bSuspicious = bSuspicious;
		return Result;
	}

	/** Small fast pass; tiles touching a large filled basin are transparently rebuilt with the big lake pad. */
	TSharedPtr<FHydroTile> BuildTile(uint32 WorldSeed, int32 TX, int32 TY)
	{
		FBuildResult Small = BuildTileInternal(WorldSeed, TX, TY, SmallPad, true);
		if (Small.bSuspicious && BigPad > SmallPad)
		{
			return BuildTileInternal(WorldSeed, TX, TY, BigPad, false).Tile;
		}
		return Small.Tile;
	}

	// ------------------------------------------------------------------ tile cache
	void WorldToTile(float X, float Y, int32& TX, int32& TY)
	{
		TX = static_cast<int32>(std::floor(static_cast<double>(X) / HTileCmD));
		TY = static_cast<int32>(std::floor(static_cast<double>(Y) / HTileCmD));
	}

	TSharedPtr<FHydroTile> GetTile(uint32 WorldSeed, int32 TX, int32 TY)
	{
		const int64 Key = PackKey(TX, TY);
		{
			FScopeLock Lock(&GTileLock);
			if (const TMap<int64, TSharedPtr<FHydroTile>>* BySeed = GTiles.Find(WorldSeed))
			{
				if (const TSharedPtr<FHydroTile>* Found = BySeed->Find(Key))
				{
					GTileStamp.FindOrAdd(WorldSeed).FindOrAdd(Key) = ++GTileCounter.FindOrAdd(WorldSeed);
					return *Found;
				}
			}
		}
		TSharedPtr<FHydroTile> Built = BuildTile(WorldSeed, TX, TY);
		{
			FScopeLock Lock(&GTileLock);
			TMap<int64, TSharedPtr<FHydroTile>>& Tiles = GTiles.FindOrAdd(WorldSeed);
			TMap<int64, uint64>& Stamps = GTileStamp.FindOrAdd(WorldSeed);
			uint64& Counter = GTileCounter.FindOrAdd(WorldSeed);
			if (const TSharedPtr<FHydroTile>* Found = Tiles.Find(Key))
			{
				Stamps.FindOrAdd(Key) = ++Counter;
				return *Found;
			}
			Tiles.Add(Key, Built);
			Stamps.Add(Key, ++Counter);
			while (Tiles.Num() > MaxCachedTiles)
			{
				int64 OldKey = 0;
				uint64 OldStamp = MAX_uint64;
				for (const TPair<int64, uint64>& Pair : Stamps)
				{
					if (Pair.Value < OldStamp)
					{
						OldStamp = Pair.Value;
						OldKey = Pair.Key;
					}
				}
				Tiles.Remove(OldKey);
				Stamps.Remove(OldKey);
			}
			return Built;
		}
	}

	TSharedPtr<FHydroTile> GetTileAt(uint32 WorldSeed, float X, float Y, int32& OutTX, int32& OutTY)
	{
		WorldToTile(X, Y, OutTX, OutTY);
		return GetTile(WorldSeed, OutTX, OutTY);
	}

	// ------------------------------------------------------------------ column query
	struct FColumnQuery
	{
		bool bInside = false;
		FExoHydroSample Sample;
		uint8 BedMaterial = static_cast<uint8>(EExoMaterial::Sand);
		bool bHasNear = false;
		float NearSurfaceZ = -1.0e9f;
		float NearLatDist = 1.0e9f;
		bool bHasCarve = false;
		float CarveT = 0.0f;
		float CarveInvSlope = 1.0f;
		float CarveLat = 0.0f;        // lateral distance outside the footprint of the winning carve candidate (0 inside)
		float CarveSurfaceZ = -1.0e9f;
		bool bCarveInside = false;
		uint8 CarveBedMat = static_cast<uint8>(EExoMaterial::Sand);
		uint8 CarveBankMat = static_cast<uint8>(EExoMaterial::Soil);
	};

	/** Cubic Hermite point between P0 and P1 with tangents M0 (at P0) and M1 (at P1). */
	FORCEINLINE void HermitePoint(float P0x, float P0y, float M0x, float M0y, float P1x, float P1y, float M1x, float M1y, float T, float& OutX, float& OutY)
	{
		const float T2 = T * T;
		const float T3 = T2 * T;
		const float H00 = 2.0f * T3 - 3.0f * T2 + 1.0f;
		const float H10 = T3 - 2.0f * T2 + T;
		const float H01 = -2.0f * T3 + 3.0f * T2;
		const float H11 = T3 - T2;
		OutX = H00 * P0x + H10 * M0x + H01 * P1x + H11 * M1x;
		OutY = H00 * P0y + H10 * M0y + H01 * P1y + H11 * M1y;
	}

	void EvaluateColumn(uint32 WorldSeed, float X, float Y, FColumnQuery& Q)
	{
		Q = FColumnQuery();
		int32 TX, TY;
		const TSharedPtr<FHydroTile> Tile = GetTileAt(WorldSeed, X, Y, TX, TY);
		if (!Tile.IsValid())
		{
			return;
		}
		const double OX = static_cast<double>(TX) * HTileCmD;
		const double OY = static_cast<double>(TY) * HTileCmD;
		const float Qx = static_cast<float>(static_cast<double>(X) - OX);
		const float Qy = static_cast<float>(static_cast<double>(Y) - OY);
		const float u = Qx * (1.0f / HCellCm);
		const float v = Qy * (1.0f / HCellCm);
		const int32 i = FMath::Clamp(static_cast<int32>(std::floor(u)), 0, HCell - 1);
		const int32 j = FMath::Clamp(static_cast<int32>(std::floor(v)), 0, HCell - 1);
		const float fu = FMath::Clamp(u - static_cast<float>(i), 0.0f, 1.0f);
		const float fv = FMath::Clamp(v - static_cast<float>(j), 0.0f, 1.0f);
		const int32 pi = i + QPad;
		const int32 pj = j + QPad;
		const FHydroCell* const C = Tile->Cells.GetData();

		auto SubmitInside = [&Q](const FExoHydroSample& S, uint8 BedMat)
		{
			if (!Q.bInside || S.DepthCm > Q.Sample.DepthCm + 1.0e-4f)
			{
				Q.bInside = true;
				Q.Sample = S;
				Q.BedMaterial = BedMat;
				Q.NearSurfaceZ = S.SurfaceZcm;
				Q.NearLatDist = 0.0f;
				Q.bHasNear = true;
			}
		};
		auto SubmitNear = [&Q](float Surface, float Lat)
		{
			if (Lat <= InfCm && (!Q.bHasNear || Lat < Q.NearLatDist - 1.0e-4f))
			{
				Q.bHasNear = true;
				Q.NearSurfaceZ = Surface;
				Q.NearLatDist = Lat;
			}
		};
		auto SubmitCarve = [&Q](float T, float InvSlope, float Lat, float SurfaceZ, bool bInsideFp, uint8 BedMat, uint8 BankMat)
		{
			if (!Q.bHasCarve || T < Q.CarveT)
			{
				Q.bHasCarve = true;
				Q.CarveT = T;
				Q.CarveInvSlope = InvSlope;
				Q.CarveLat = Lat;
				Q.CarveSurfaceZ = SurfaceZ;
				Q.bCarveInside = bInsideFp;
				Q.CarveBedMat = BedMat;
				Q.CarveBankMat = BankMat;
			}
		};

		// ---- lakes: bilinear depth field over the 4 surrounding hydro cells
		{
			const FHydroCell& C00 = C[pi * SDim + pj];
			const FHydroCell& C10 = C[(pi + 1) * SDim + pj];
			const FHydroCell& C01 = C[pi * SDim + (pj + 1)];
			const FHydroCell& C11 = C[(pi + 1) * SDim + (pj + 1)];
			const float W00 = (1.0f - fu) * (1.0f - fv);
			const float W10 = fu * (1.0f - fv);
			const float W01 = (1.0f - fu) * fv;
			const float W11 = fu * fv;
			const uint8 LakeT = static_cast<uint8>(EExoWaterBody::Lake);
			const float D00 = C00.Type == LakeT ? C00.LevelOrDepth : 0.0f;
			const float D10 = C10.Type == LakeT ? C10.LevelOrDepth : 0.0f;
			const float D01 = C01.Type == LakeT ? C01.LevelOrDepth : 0.0f;
			const float D11 = C11.Type == LakeT ? C11.LevelOrDepth : 0.0f;
			const float LevelW = (C00.Type == LakeT ? W00 : 0.0f) + (C10.Type == LakeT ? W10 : 0.0f)
				+ (C01.Type == LakeT ? W01 : 0.0f) + (C11.Type == LakeT ? W11 : 0.0f);
			if (LevelW > 1.0e-6f)
			{
				const float D = W00 * D00 + W10 * D10 + W01 * D01 + W11 * D11;
				const float LevelSum = (C00.Type == LakeT ? W00 * C00.SurfaceZ : 0.0f) + (C10.Type == LakeT ? W10 * C10.SurfaceZ : 0.0f)
					+ (C01.Type == LakeT ? W01 * C01.SurfaceZ : 0.0f) + (C11.Type == LakeT ? W11 * C11.SurfaceZ : 0.0f);
				const float Level = LevelSum / LevelW;
				const float GU = (1.0f - fv) * (D10 - D00) + fv * (D11 - D01);
				const float GV = (1.0f - fu) * (D01 - D00) + fu * (D11 - D10);
				const float Grad = FMath::Sqrt(GU * GU + GV * GV) * (1.0f / HCellCm);
				const FHydroCell* Dom = nullptr;
				float DomW = -1.0f;
				if (C00.Type == LakeT && W00 > DomW) { Dom = &C00; DomW = W00; }
				if (C10.Type == LakeT && W10 > DomW) { Dom = &C10; DomW = W10; }
				if (C01.Type == LakeT && W01 > DomW) { Dom = &C01; DomW = W01; }
				if (C11.Type == LakeT && W11 > DomW) { Dom = &C11; DomW = W11; }
				if (Dom)
				{
					if (D >= LakeShoreCutCm)
					{
						// Shore toe: depth starts at 0 with zero slope (smooth waterline) and ramps to the
						// natural basin depth + LakeBedOffsetCm shaved off the basin floor.
						const float E = D - LakeShoreCutCm;
						const float S1 = SmoothStepF(0.0f, LakeShoreNaturalRampCm, E);
						const float S2 = SmoothStepF(0.0f, LakeShaveRampCm, E);
						// derivatives of the smoothsteps
						const float T1 = FMath::Clamp(E / LakeShoreNaturalRampCm, 0.0f, 1.0f);
						const float T2 = FMath::Clamp(E / LakeShaveRampCm, 0.0f, 1.0f);
						const float D1 = (T1 > 0.0f && T1 < 1.0f) ? (6.0f * T1 * (1.0f - T1) / LakeShoreNaturalRampCm) : 0.0f;
						const float D2 = (T2 > 0.0f && T2 < 1.0f) ? (6.0f * T2 * (1.0f - T2) / LakeShaveRampCm) : 0.0f;
						float Depth = D * S1 + LakeBedOffsetCm * S2;
						const float DDepthDe = S1 + D * D1 + LakeBedOffsetCm * D2;
						Depth = FMath::Max(Depth, 0.05f);
						const float Bed = Level - Depth;
						const float GG = Grad * DDepthDe;
						const float InvS = 1.0f / FMath::Sqrt(1.0f + GG * GG);
						// submerged shallow ring = Sand (smooth depth contour), deeper bed = Soil; the very margin stays Soil
						const uint8 Mat = static_cast<uint8>((Depth > ExoHydrology::CarveBedMinDepthCm && Depth < LakeSandDepthCm) ? EExoMaterial::Sand : EExoMaterial::Soil);
						FExoHydroSample S;
						S.Type = EExoWaterBody::Lake;
						S.SurfaceZcm = Level;
						S.BedZcm = Bed;
						S.DepthCm = Depth;
						S.FlowDir = FVector2D(1.0, 0.0);
						S.FlowSpeedCmS = 0.0f;
						S.RegionId = Dom->RegionId;
						SubmitInside(S, Mat);
						SubmitCarve(Bed, InvS, 0.0f, Level, true, Mat, static_cast<uint8>(EExoMaterial::Soil));
					}
					else if (D > 0.0f)
					{
						const float G = FMath::Max(Grad, 1.0e-4f);
						const float Lat = (LakeShoreCutCm - D) / G;
						if (Lat <= InfCm)
						{
							SubmitNear(Level, Lat);
							SubmitCarve(Level + BankRise * Lat, InvBankSlope, Lat, Level, false, static_cast<uint8>(EExoMaterial::Sand), static_cast<uint8>(EExoMaterial::Soil));
						}
					}
				}
			}
		}

		// ---- rivers / streams / waterfalls: smooth bands around the smoothed centreline splines
		constexpr float PiF = 3.14159265f;
		for (int32 a = pi - 2; a <= pi + 2; ++a)
		{
			for (int32 b = pj - 2; b <= pj + 2; ++b)
			{
				const FHydroCell& Cell = C[a * SDim + b];
				if (!IsFlowType(Cell.Type))
				{
					continue;
				}
				const float P0x = (static_cast<float>(a - QPad) + 0.5f) * HCellCm + Cell.OffX;
				const float P0y = (static_cast<float>(b - QPad) + 0.5f) * HCellCm + Cell.OffY;
				const uint8 BankMat = static_cast<uint8>(Cell.BedMaterial == static_cast<uint8>(EExoMaterial::Stone) ? EExoMaterial::Stone : EExoMaterial::Soil);

				const int32 ra = a + (Cell.RecDir >= 0 ? DX8[Cell.RecDir] : 0);
				const int32 rb = b + (Cell.RecDir >= 0 ? DY8[Cell.RecDir] : 0);
				const bool bRecIn = Cell.RecDir >= 0 && ra >= 0 && rb >= 0 && ra < SDim && rb < SDim;
				const FHydroCell* RecCell = bRecIn ? &C[ra * SDim + rb] : nullptr;
				const bool bRecFlow = RecCell && IsFlowType(RecCell->Type);
				const bool bRecLake = RecCell && RecCell->Type == static_cast<uint8>(EExoWaterBody::Lake);

				if (bRecFlow || bRecLake)
				{
					const float P1x = (static_cast<float>(ra - QPad) + 0.5f) * HCellCm + (bRecFlow ? RecCell->OffX : 0.0f);
					const float P1y = (static_cast<float>(rb - QPad) + 0.5f) * HCellCm + (bRecFlow ? RecCell->OffY : 0.0f);
					const float Vx = P1x - P0x;
					const float Vy = P1y - P0y;
					const float L = FMath::Sqrt(Vx * Vx + Vy * Vy);
					const float M0x = Cell.TanX * (0.5f * L);
					const float M0y = Cell.TanY * (0.5f * L);
					const float M1x = bRecFlow ? RecCell->TanX * (0.5f * L) : 0.0f;
					const float M1y = bRecFlow ? RecCell->TanY * (0.5f * L) : 0.0f;

					// Closest point on the cubic Hermite centreline (4 linear sub-segments; smooth enough at 2 m).
					float BestDist2 = 1.0e30f;
					float Tg = 0.0f;
					float Ax, Ay;
					HermitePoint(P0x, P0y, M0x, M0y, P1x, P1y, M1x, M1y, 0.0f, Ax, Ay);
					for (int32 k = 0; k < 4; ++k)
					{
						float Bx, By;
						HermitePoint(P0x, P0y, M0x, M0y, P1x, P1y, M1x, M1y, 0.25f * static_cast<float>(k + 1), Bx, By);
						const float Sx = Bx - Ax;
						const float Sy = By - Ay;
						const float Len2 = FMath::Max(Sx * Sx + Sy * Sy, 1.0e-6f);
						const float U = FMath::Clamp(((Qx - Ax) * Sx + (Qy - Ay) * Sy) / Len2, 0.0f, 1.0f);
						const float Cx = Ax + Sx * U;
						const float Cy = Ay + Sy * U;
						const float Dx = Qx - Cx;
						const float Dy = Qy - Cy;
						const float Dist2 = Dx * Dx + Dy * Dy;
						if (Dist2 < BestDist2)
						{
							BestDist2 = Dist2;
							Tg = 0.25f * (static_cast<float>(k) + U);
						}
						Ax = Bx;
						Ay = By;
					}
					const float Dist = FMath::Sqrt(BestDist2);
					const float Ts = Tg * Tg * (3.0f - 2.0f * Tg);
					const float R = Cell.Radius + ((bRecFlow ? RecCell->Radius : 0.0f) - Cell.Radius) * Ts;
					const float SAt = Cell.SurfaceZ + (RecCell->SurfaceZ - Cell.SurfaceZ) * Tg;
					const float DAt = Cell.Depth + ((bRecFlow ? RecCell->Depth : 0.0f) - Cell.Depth) * Ts;
					if (R > 1.0f && Dist <= R)
					{
						const float q = Dist / R;
						const float U = 0.5f * (1.0f + FMath::Cos(PiF * q));
						const float LocalDepth = DAt * U;
						const float Bed = SAt - LocalDepth;
						const float Grad = FMath::Abs(DAt * (PiF / (2.0f * R)) * FMath::Sin(PiF * q));
						const float DirX = Cell.DirX + ((bRecFlow ? RecCell->DirX : Cell.DirX) - Cell.DirX) * Ts;
						const float DirY = Cell.DirY + ((bRecFlow ? RecCell->DirY : Cell.DirY) - Cell.DirY) * Ts;
						const float DLen = FMath::Sqrt(DirX * DirX + DirY * DirY);
						const float Speed = Cell.Speed + ((bRecFlow ? RecCell->Speed : Cell.Speed) - Cell.Speed) * Ts;
						FExoHydroSample S;
						S.Type = static_cast<EExoWaterBody>(Cell.Type);
						S.SurfaceZcm = SAt;
						S.BedZcm = Bed;
						S.DepthCm = LocalDepth;
						S.FlowDir = DLen > 1.0e-5f ? FVector2D(DirX / DLen, DirY / DLen) : FVector2D(1.0, 0.0);
						S.FlowSpeedCmS = Speed;
						S.RegionId = Cell.RegionId;
						S.SourceId = Cell.SourceId;
						SubmitInside(S, Cell.BedMaterial);
						SubmitCarve(Bed, 1.0f / FMath::Sqrt(1.0f + Grad * Grad), 0.0f, SAt, true, Cell.BedMaterial, BankMat);
					}
					else
					{
						const float Lat = Dist - R;
						if (Lat <= InfCm)
						{
							SubmitNear(SAt, Lat);
							SubmitCarve(SAt + BankRise * Lat, InvBankSlope, Lat, SAt, false, Cell.BedMaterial, BankMat);
						}
					}
				}
				else
				{
					// Terminal pool: smooth disc of radius R around the smoothed cell centre centreline.
					const float dx = Qx - P0x;
					const float dy = Qy - P0y;
					const float Dist = FMath::Sqrt(dx * dx + dy * dy);
					const float R = Cell.Radius;
					if (R > 1.0f && Dist <= R)
					{
						const float q = Dist / R;
						const float U = 0.5f * (1.0f + FMath::Cos(PiF * q));
						const float LocalDepth = Cell.Depth * U;
						const float Bed = Cell.SurfaceZ - LocalDepth;
						const float Grad = FMath::Abs(Cell.Depth * (PiF / (2.0f * R)) * FMath::Sin(PiF * q));
						FExoHydroSample S;
						S.Type = static_cast<EExoWaterBody>(Cell.Type);
						S.SurfaceZcm = Cell.SurfaceZ;
						S.BedZcm = Bed;
						S.DepthCm = LocalDepth;
						S.FlowDir = FVector2D(Cell.DirX, Cell.DirY);
						S.FlowSpeedCmS = Cell.Speed;
						S.RegionId = Cell.RegionId;
						S.SourceId = Cell.SourceId;
						SubmitInside(S, Cell.BedMaterial);
						SubmitCarve(Bed, 1.0f / FMath::Sqrt(1.0f + Grad * Grad), 0.0f, Cell.SurfaceZ, true, Cell.BedMaterial, BankMat);
					}
					else
					{
						const float Lat = Dist - R;
						if (Lat <= InfCm)
						{
							SubmitNear(Cell.SurfaceZ, Lat);
							SubmitCarve(Cell.SurfaceZ + BankRise * Lat, InvBankSlope, Lat, Cell.SurfaceZ, false, Cell.BedMaterial, BankMat);
						}
					}
				}
			}
		}
	}
	FORCEINLINE float FringeWetness(float AboveSurfaceCm)
	{
		if (AboveSurfaceCm <= 0.0f)
		{
			return 1.0f;
		}
		if (AboveSurfaceCm >= CapillaryCm)
		{
			return 0.0f;
		}
		return 1.0f - SmoothStepF(0.0f, CapillaryCm, AboveSurfaceCm);
	}
}

// ============================================================================
// ExoHydrology public API
// ============================================================================
namespace ExoHydrology
{
	FExoHydroSample GetCellSample(uint32 WorldSeed, const FIntVector& Cell)
	{
		const float X = static_cast<float>(Cell.X) * 100.0f + 50.0f;
		const float Y = static_cast<float>(Cell.Y) * 100.0f + 50.0f;
		return SampleColumn(WorldSeed, X, Y);
	}

	bool IsBaselineWaterCell(uint32 WorldSeed, const FIntVector& Cell, FExoHydroSample* OutSample)
	{
		const FExoHydroSample S = GetCellSample(WorldSeed, Cell);
		if (OutSample)
		{
			*OutSample = S;
		}
		if (S.Type == EExoWaterBody::None)
		{
			return false;
		}
		const float BottomZ = static_cast<float>(Cell.Z) * 100.0f;
		return BottomZ < S.SurfaceZcm;
	}

	float GetBaselineFill(uint32 WorldSeed, const FIntVector& Cell, FExoHydroSample* OutSample)
	{
		const FExoHydroSample S = GetCellSample(WorldSeed, Cell);
		if (OutSample)
		{
			*OutSample = S;
		}
		if (S.Type == EExoWaterBody::None)
		{
			return 0.0f;
		}
		const float BottomZ = static_cast<float>(Cell.Z) * 100.0f;
		return FMath::Clamp((S.SurfaceZcm - BottomZ) / 100.0f, 0.0f, 1.0f);
	}

	float GetBaselineSurfaceZ(uint32 WorldSeed, float XCm, float YCm)
	{
		FColumnQuery Q;
		EvaluateColumn(WorldSeed, XCm, YCm, Q);
		return Q.bInside ? Q.Sample.SurfaceZcm : -1.0e9f;
	}

	FExoHydroSample SampleColumn(uint32 WorldSeed, float XCm, float YCm)
	{
		FColumnQuery Q;
		EvaluateColumn(WorldSeed, XCm, YCm, Q);
		return Q.bInside ? Q.Sample : FExoHydroSample();
	}

	float GetBaselineWetness(uint32 WorldSeed, float XCm, float YCm, float ZCm)
	{
		FColumnQuery Q;
		EvaluateColumn(WorldSeed, XCm, YCm, Q);
		if (!Q.bHasNear)
		{
			return 0.0f;
		}
		if (Q.bInside)
		{
			return FringeWetness(ZCm - Q.Sample.SurfaceZcm);
		}
		const float LatW = 1.0f - SmoothStepF(0.0f, WetnessLateralCm, Q.NearLatDist);
		if (LatW <= 0.0f)
		{
			return 0.0f;
		}
		return LatW * FringeWetness(ZCm - Q.NearSurfaceZ);
	}

	float CarveSdfCm(const FExoWorldGenerator& World, uint32 WorldSeed, const FVector& WorldPosCm, float InSdfCm, uint8& InOutMaterial)
	{
		const float X = static_cast<float>(WorldPosCm.X);
		const float Y = static_cast<float>(WorldPosCm.Y);
		const float Natural = World.GetHeightCm(X, Y);
		return ApplyCarveCm(WorldSeed, X, Y, static_cast<float>(WorldPosCm.Z), Natural, InSdfCm, InOutMaterial);
	}

	FString DescribeAlgorithm()
	{
		return FString::Printf(
			TEXT("ExoHydrology: 256 m tiles, 8 m grid (32x32 core; compute pads %d/%d cells small/big, %d-cell stored ring), tile LRU + 512 m height blocks. ")
			TEXT("Priority-Flood+eps (%.2f cm) + D8 + accumulation. Lake: basin fully inside the compute grid, bbox <= %d cells (%d m), >= %d cells deeper than %.0f cm, safety cap %.0f cm. ")
			TEXT("Stream acc >= %.0f (width %.1f-%.1f m, depth %.0f-%.0f cm), River acc >= %.0f (width to %.1f m at acc %.0f, depth to %.0f cm), Waterfall drop >= %.0f cm/link at slope >= %.2f. ")
			TEXT("Carve: smoothed spline centreline, cosine U bed, %.2f bank slope (%d-%d cm blend into natural terrain), bed/bank material shell %.0f cm. ")
			TEXT("Stage 5.2 river network: every flowing branch starts at a headwater source (flow cell with no upstream flowing contributor and no upstream lake) with power = %.4f m^3/s per upstream 8 m cell (clamp %.2f..%.0f m^3/s); tributaries merge with accumulated discharge/width; rivers end in a lake (lake-anchored river-body RegionId) or, rarely, at an outlet/terminal pool; lake outflows are fed by the lake. CollectRiversInBox/CollectRiverSourcesInBox are tile-cached. ")
			TEXT("Stage 5.4 river safety: sources only on uplands (drop >= %.0f cm = %.0f m within %d flow steps or to the lake entered, not filled, not adjacent to a lake, above the lowest %.0f%% of its local watershed window (+/- %d cells), local relief >= %.0f cm); flow whose catchment enters from outside the tile grid is externally fed; invalid true heads are trimmed cell by cell until the reach merges or reaches a lake. Strictly descending profile: surface drop >= %.2f cm per flow->flow link, river->lake surface >= lake level; lake arms absorb flow cells whose bank ceiling is below the lake level; surfaces sit >= %.0f cm bank clearance (+ %.0f cm carve margin) below all non-lake terrain within +/- %d hydro cells (%d m) so both banks and the spill neighbourhood are always above the water (subtractive carve: channels cut deeper in lowlands)."),
			SmallPad * 2, BigPad * 2, QPad * 2, FloodEpsilonCm, LakeMaxBasinSpan, LakeMaxBasinSpan * 8, LakeMinCells, LakeMinDepthCm, LakeMaxDepthCm,
			StreamAcc, StreamWidthMinCm * 0.01f, StreamWidthMaxCm * 0.01f, StreamDepthMinCm, StreamDepthMaxCm,
			RiverAcc, RiverWidthMaxCm * 0.01f, RiverAcc + RiverAccSat, RiverDepthMaxCm, WaterfallDropCm, WaterfallSlopeMin,
			BankRise, static_cast<int32>(BankBlendStartCm), static_cast<int32>(BankBlendEndCm), CarveMaterialShellCm,
			RainM3sPerCell, MinSourcePowerM3s, MaxSourcePowerM3s,
			MinSourceDropCm, MinSourceDropCm * 0.01f, TermWindowSteps, SourceBasinMinFrac * 100.0f, BasinWindowCells, SourceHillReliefCm,
			MinStepDropCm, BankClearanceCm, CarveBleedMarginCm, SpillCells, SpillCells * 8);
	}
	void CollectLakesInBox(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FDebugLake>& OutLakes)
	{
		OutLakes.Reset();
		const double MinX = FMath::Min(BoxCm.Min.X, BoxCm.Max.X);
		const double MaxX = FMath::Max(BoxCm.Min.X, BoxCm.Max.X);
		const double MinY = FMath::Min(BoxCm.Min.Y, BoxCm.Max.Y);
		const double MaxY = FMath::Max(BoxCm.Min.Y, BoxCm.Max.Y);
		int32 TX0 = static_cast<int32>(std::floor(MinX / HTileCmD)) - 1;
		int32 TX1 = static_cast<int32>(std::floor(MaxX / HTileCmD)) + 1;
		int32 TY0 = static_cast<int32>(std::floor(MinY / HTileCmD)) - 1;
		int32 TY1 = static_cast<int32>(std::floor(MaxY / HTileCmD)) + 1;
		if (TX1 - TX0 > 24) { TX1 = TX0 + 24; }
		if (TY1 - TY0 > 24) { TY1 = TY0 + 24; }
		if (TX1 < TX0 || TY1 < TY0)
		{
			return;
		}

		TMap<int64, TSharedPtr<FHydroTile>> Tiles;
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				Tiles.Add(PackKey(tx, ty), GetTile(WorldSeed, tx, ty));
			}
		}
		auto CellAt = [&Tiles, TX0, TX1, TY0, TY1](int32 GX, int32 GY) -> const FHydroCell*
		{
			const int32 tx = FloorDiv(GX, HCell);
			const int32 ty = FloorDiv(GY, HCell);
			if (tx < TX0 || tx > TX1 || ty < TY0 || ty > TY1)
			{
				return nullptr;
			}
			const TSharedPtr<FHydroTile>* Tile = Tiles.Find(PackKey(tx, ty));
			if (!Tile || !Tile->IsValid())
			{
				return nullptr;
			}
			const int32 li = GX - tx * HCell;
			const int32 lj = GY - ty * HCell;
			return &(*Tile)->Cells[(li + QPad) * SDim + (lj + QPad)];
		};

		const uint8 LakeT = static_cast<uint8>(EExoWaterBody::Lake);
		TSet<uint64> Visited;
		TArray<FIntPoint> Stack;
		struct FAcc
		{
			double SumX = 0.0;
			double SumY = 0.0;
			double SumLevel = 0.0;
			double SumWeight = 0.0;
			int32 Count = 0;
		};
		TArray<FDebugLake> Found;
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				const TSharedPtr<FHydroTile>& Tile = Tiles.FindChecked(PackKey(tx, ty));
				for (int32 li = 0; li < HCell; ++li)
				{
					for (int32 lj = 0; lj < HCell; ++lj)
					{
						const FHydroCell& C = Tile->Cells[(li + QPad) * SDim + (lj + QPad)];
						if (C.Type != LakeT)
						{
							continue;
						}
						const int32 GX = tx * HCell + li;
						const int32 GY = ty * HCell + lj;
						const uint64 Key = (static_cast<uint64>(static_cast<uint32>(GX)) << 32) | static_cast<uint64>(static_cast<uint32>(GY));
						if (Visited.Contains(Key))
						{
							continue;
						}
						FAcc Acc;
						Stack.Reset();
						Visited.Add(Key);
						Stack.Add(FIntPoint(GX, GY));
						while (Stack.Num() > 0)
						{
							const FIntPoint P = Stack.Pop();
							const FHydroCell* PC = CellAt(P.X, P.Y);
							if (!PC)
							{
								continue;
							}
							const double W = static_cast<double>(FMath::Max(1.0f, PC->LevelOrDepth));
							Acc.SumX += (static_cast<double>(P.X) + 0.5) * HCellCm * W;
							Acc.SumY += (static_cast<double>(P.Y) + 0.5) * HCellCm * W;
							Acc.SumWeight += W;
							Acc.SumLevel += static_cast<double>(PC->SurfaceZ) * W;
							++Acc.Count;
							for (int32 k = 0; k < 8; ++k)
							{
								const int32 NX = P.X + DX8[k];
								const int32 NY = P.Y + DY8[k];
								const uint64 NKey = (static_cast<uint64>(static_cast<uint32>(NX)) << 32) | static_cast<uint64>(static_cast<uint32>(NY));
								if (Visited.Contains(NKey))
								{
									continue;
								}
								const FHydroCell* NC = CellAt(NX, NY);
								if (NC && NC->Type == LakeT)
								{
									Visited.Add(NKey);
									Stack.Add(FIntPoint(NX, NY));
								}
							}
						}
						if (Acc.Count <= 0 || Acc.SumWeight <= 0.0)
						{
							continue;
						}
						const FVector2D Centre(Acc.SumX / Acc.SumWeight, Acc.SumY / Acc.SumWeight);
						if (Centre.X >= MinX && Centre.X <= MaxX && Centre.Y >= MinY && Centre.Y <= MaxY)
						{
							FDebugLake Lake;
							Lake.CenterCm = Centre;
							Lake.RadiusCm = FMath::Sqrt(static_cast<float>(Acc.Count) * HCellAreaM2 / 3.14159265f) * 100.0f;
							Lake.SurfaceZcm = static_cast<float>(Acc.SumLevel / Acc.SumWeight);
							Found.Add(Lake);
						}
					}
				}
			}
		}
		Found.Sort([](const FDebugLake& A, const FDebugLake& B)
		{
			if (A.CenterCm.X != B.CenterCm.X) { return A.CenterCm.X < B.CenterCm.X; }
			if (A.CenterCm.Y != B.CenterCm.Y) { return A.CenterCm.Y < B.CenterCm.Y; }
			return A.SurfaceZcm < B.SurfaceZcm;
		});
		OutLakes = MoveTemp(Found);
	}

	// ------------------------------------------------------------------ internal helpers
	void PrepareCarveColumn(uint32 WorldSeed, float XCm, float YCm, float NaturalHeightCm, FCarveColumn& Out)
	{
		Out = FCarveColumn();
		FColumnQuery Q;
		EvaluateColumn(WorldSeed, XCm, YCm, Q);
		if (!Q.bHasCarve)
		{
			return;
		}
		float T = Q.CarveT;
		if (!Q.bCarveInside)
		{
			// Bank cut: ease the gentle bank profile into the natural terrain over a limited width so
			// steep hillsides are never cut into wide terraces and the cut fades out with zero step.
			const float Lat = Q.CarveLat;
			if (Lat >= BankBlendEndCm)
			{
				return;
			}
			const float W = 1.0f - SmoothStepF(BankBlendStartCm, BankBlendEndCm, Lat);
			if (W <= 1.0e-3f)
			{
				return;
			}
			T = NaturalHeightCm + (T - NaturalHeightCm) * W;
		}
		// Subtractive carving only: a target at or above the natural ground cannot remove anything.
		if (T >= NaturalHeightCm - 0.5f || T > NaturalHeightCm + CarveInactiveMarginCm)
		{
			return;
		}
		Out.bActive = true;
		Out.TargetZcm = T;
		Out.InvSlope = Q.CarveInvSlope;
		Out.bUseBedMaterial = Q.bCarveInside && (Q.CarveSurfaceZ - T) > CarveBedMinDepthCm;
		Out.BedMaterial = Q.CarveBedMat;
		Out.BankMaterial = Q.CarveBankMat;
		Out.bInsideFootprint = Q.bCarveInside;
	}
	float ApplyCarveCm(uint32 WorldSeed, float XCm, float YCm, float ZCm, float NaturalHeightCm, float InSdfCm, uint8& InOutMaterial)
	{
		FCarveColumn Col;
		PrepareCarveColumn(WorldSeed, XCm, YCm, NaturalHeightCm, Col);
		return ApplyCarveColumnCm(Col, ZCm, InSdfCm, InOutMaterial);
	}

	float GetCarvedGroundHeightCm(uint32 WorldSeed, float XCm, float YCm)
	{
		const TSharedPtr<FSeedState> SeedState = GetSeedState(WorldSeed);
		const float Natural = SeedState->Generator->GetHeightCm(XCm, YCm);
		FCarveColumn Col;
		PrepareCarveColumn(WorldSeed, XCm, YCm, Natural, Col);
		return Col.bActive ? Col.TargetZcm : Natural;
	}

	bool ChunkNeedsCarve(uint32 WorldSeed, float MinXCm, float MaxXCm, float MinYCm, float MaxYCm)
	{
		const int32 TX0 = static_cast<int32>(std::floor((static_cast<double>(MinXCm) - InfCm) / HTileCmD));
		const int32 TX1 = static_cast<int32>(std::floor((static_cast<double>(MaxXCm) + InfCm) / HTileCmD));
		const int32 TY0 = static_cast<int32>(std::floor((static_cast<double>(MinYCm) - InfCm) / HTileCmD));
		const int32 TY1 = static_cast<int32>(std::floor((static_cast<double>(MaxYCm) + InfCm) / HTileCmD));
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, tx, ty);
				if (!Tile.IsValid())
				{
					continue;
				}
				const double OX = static_cast<double>(tx) * HTileCmD;
				const double OY = static_cast<double>(ty) * HTileCmD;
				const double BMinX = static_cast<double>(MinXCm) - InfCm;
				const double BMaxX = static_cast<double>(MaxXCm) + InfCm;
				const double BMinY = static_cast<double>(MinYCm) - InfCm;
				const double BMaxY = static_cast<double>(MaxYCm) + InfCm;
				int32 A0 = static_cast<int32>(std::floor((BMinX - OX) / HCellCm)) + QPad;
				int32 A1 = static_cast<int32>(std::floor((BMaxX - OX) / HCellCm)) + QPad;
				int32 B0 = static_cast<int32>(std::floor((BMinY - OY) / HCellCm)) + QPad;
				int32 B1 = static_cast<int32>(std::floor((BMaxY - OY) / HCellCm)) + QPad;
				A0 = FMath::Max(A0, 0); A1 = FMath::Min(A1, SDim - 1);
				B0 = FMath::Max(B0, 0); B1 = FMath::Min(B1, SDim - 1);
				const FHydroCell* const C = Tile->Cells.GetData();
				for (int32 a = A0; a <= A1; ++a)
				{
					for (int32 b = B0; b <= B1; ++b)
					{
						if (IsWaterType(C[a * SDim + b].Type))
						{
							return true;
						}
					}
				}
			}
		}
		return false;
	}

	// ------------------------------------------------------------------ diagnostics
	void DebugGetTileStats(uint32 WorldSeed, int32 TileX, int32 TileY, FTileStats& OutStats)
	{
		OutStats = FTileStats();
		const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, TileX, TileY);
		if (!Tile.IsValid())
		{
			return;
		}
		TMap<uint16, int32> LakeArea;
		TSet<uint16> FlowRegions;
		for (int32 li = 0; li < HCell; ++li)
		{
			for (int32 lj = 0; lj < HCell; ++lj)
			{
				const FHydroCell& C = Tile->Cells[(li + QPad) * SDim + (lj + QPad)];
				++OutStats.CoreCells;
				if (IsFlowType(C.Type))
				{
					FlowRegions.Add(C.RegionId);
				}
				switch (C.Type)
				{
				case static_cast<uint8>(EExoWaterBody::Stream): ++OutStats.StreamCells; break;
				case static_cast<uint8>(EExoWaterBody::River): ++OutStats.RiverCells; break;
				case static_cast<uint8>(EExoWaterBody::Waterfall): ++OutStats.WaterfallCells; break;
				case static_cast<uint8>(EExoWaterBody::Lake):
					++OutStats.LakeCells;
					OutStats.MaxLakeDepthCm = FMath::Max(OutStats.MaxLakeDepthCm, C.LevelOrDepth);
					LakeArea.FindOrAdd(C.RegionId) += 1;
					break;
				default: break;
				}
			}
		}
		OutStats.LakeBodies = LakeArea.Num();
		OutStats.FlowBodies = FlowRegions.Num();
		for (const TPair<uint16, int32>& Pair : LakeArea)
		{
			OutStats.LakeBodyMaxArea = FMath::Max(OutStats.LakeBodyMaxArea, Pair.Value);
		}
	}

	void DebugValidateTile(uint32 WorldSeed, int32 TileX, int32 TileY, FFlowValidation& Out)
	{
		Out = FFlowValidation();
		const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, TileX, TileY);
		if (!Tile.IsValid())
		{
			return;
		}
		const TSharedPtr<FSeedState> SeedState = GetSeedState(WorldSeed);
		const FExoWorldGenerator& Gen = *SeedState->Generator;
		const FHydroCell* const C = Tile->Cells.GetData();
		const uint8 LakeT = static_cast<uint8>(EExoWaterBody::Lake);
		for (int32 li = 0; li < HCell; ++li)
		{
			for (int32 lj = 0; lj < HCell; ++lj)
			{
				const int32 a = li + QPad;
				const int32 b = lj + QPad;
				const int32 c = a * SDim + b;
				const FHydroCell& Cell = C[c];
				++Out.CoreCells;
				if (!IsWaterType(Cell.Type))
				{
					continue;
				}
				++Out.WaterCells;
				const float X = CellCentreX(TileX * HCell + li);
				const float Y = CellCentreY(TileY * HCell + lj);
				const float Ground = Gen.GetHeightCm(X, Y);
				if (Cell.Type == LakeT)
				{
					++Out.LakeCellsChecked;
					if (Cell.LevelOrDepth <= 0.0f)
					{
						++Out.BedAboveSurface;
					}
					for (int32 k = 0; k < 8; ++k)
					{
						const int32 na = a + DX8[k];
						const int32 nb = b + DY8[k];
						if (na < 0 || nb < 0 || na >= SDim || nb >= SDim)
						{
							continue;
						}
						const FHydroCell& N = C[na * SDim + nb];
						if (N.Type == LakeT && N.RegionId == Cell.RegionId)
						{
							const float Step = FMath::Abs(N.SurfaceZ - Cell.SurfaceZ);
							if (Step > FMath::Max(0.05f, FMath::Abs(Cell.SurfaceZ) * 1.0e-5f))
							{
								++Out.LakeLevelSteps;
								Out.MaxLakeLevelStepCm = FMath::Max(Out.MaxLakeLevelStepCm, Step);
							}
						}
					}
					continue;
				}
				if (!IsFlowType(Cell.Type))
				{
					continue;
				}
				++Out.FlowCells;
				if (Cell.Depth <= 0.0f || Cell.Radius <= 0.0f)
				{
					++Out.BedAboveSurface;
				}
				if (Cell.SurfaceZ > Ground - 1.0f)
				{
					++Out.FreeboardViolations;
					Out.MaxFreeboardOverCm = FMath::Max(Out.MaxFreeboardOverCm, Cell.SurfaceZ - Ground);
				}
				if (Cell.RecDir >= 0)
				{
					const int32 ra = a + DX8[Cell.RecDir];
					const int32 rb = b + DY8[Cell.RecDir];
					if (ra >= 0 && rb >= 0 && ra < SDim && rb < SDim)
					{
						const FHydroCell& R = C[ra * SDim + rb];
						if (IsWaterType(R.Type))
						{
							++Out.CheckedLinks;
							if (Cell.SurfaceZ < R.SurfaceZ - 1.0e-3f)
							{
								++Out.UphillLinks;
								Out.MaxUphillCm = FMath::Max(Out.MaxUphillCm, R.SurfaceZ - Cell.SurfaceZ);
							}
						}
					}
				}
			}
		}
	}
	void DebugCollectLakeInfos(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FDebugLakeInfo>& OutLakes)
	{
		OutLakes.Reset();
		const double MinX = FMath::Min(BoxCm.Min.X, BoxCm.Max.X);
		const double MaxX = FMath::Max(BoxCm.Min.X, BoxCm.Max.X);
		const double MinY = FMath::Min(BoxCm.Min.Y, BoxCm.Max.Y);
		const double MaxY = FMath::Max(BoxCm.Min.Y, BoxCm.Max.Y);
		const int32 TX0 = static_cast<int32>(std::floor(MinX / HTileCmD)) - 1;
		const int32 TX1 = static_cast<int32>(std::floor(MaxX / HTileCmD)) + 1;
		const int32 TY0 = static_cast<int32>(std::floor(MinY / HTileCmD)) - 1;
		const int32 TY1 = static_cast<int32>(std::floor(MaxY / HTileCmD)) + 1;
		struct FAcc
		{
			double SumX = 0.0, SumY = 0.0, SumW = 0.0, SumLevel = 0.0;
			float MaxDepth = 0.0f;
			int32 Count = 0;
		};
		TMap<uint16, FAcc> Accs;
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, tx, ty);
				if (!Tile.IsValid()) continue;
				for (int32 li = 0; li < HCell; ++li)
				{
					for (int32 lj = 0; lj < HCell; ++lj)
					{
						const FHydroCell& C = Tile->Cells[(li + QPad) * SDim + (lj + QPad)];
						if (C.Type != static_cast<uint8>(EExoWaterBody::Lake)) continue;
						FAcc& A = Accs.FindOrAdd(C.RegionId);
						const double W = static_cast<double>(FMath::Max(1.0f, C.LevelOrDepth));
						A.SumX += (static_cast<double>(tx * HCell + li) + 0.5) * HCellCm * W;
						A.SumY += (static_cast<double>(ty * HCell + lj) + 0.5) * HCellCm * W;
						A.SumW += W;
						A.SumLevel += static_cast<double>(C.SurfaceZ) * W;
						A.MaxDepth = FMath::Max(A.MaxDepth, C.LevelOrDepth);
						++A.Count;
					}
				}
			}
		}
		for (const TPair<uint16, FAcc>& Pair : Accs)
		{
			const FAcc& A = Pair.Value;
			if (A.Count <= 0 || A.SumW <= 0.0) continue;
			const FVector2D Centre(A.SumX / A.SumW, A.SumY / A.SumW);
			if (Centre.X < MinX || Centre.X > MaxX || Centre.Y < MinY || Centre.Y > MaxY) continue;
			FDebugLakeInfo Info;
			Info.CenterCm = Centre;
			Info.RadiusCm = FMath::Sqrt(static_cast<float>(A.Count) * HCellAreaM2 / 3.14159265f) * 100.0f;
			Info.SurfaceZcm = static_cast<float>(A.SumLevel / A.SumW);
			Info.MaxDepthCm = A.MaxDepth;
			Info.CellCount = A.Count;
			Info.RegionId = Pair.Key;
			OutLakes.Add(Info);
		}
		OutLakes.Sort([](const FDebugLakeInfo& A, const FDebugLakeInfo& B)
		{
			if (A.CenterCm.X != B.CenterCm.X) return A.CenterCm.X < B.CenterCm.X;
			if (A.CenterCm.Y != B.CenterCm.Y) return A.CenterCm.Y < B.CenterCm.Y;
			return A.SurfaceZcm < B.SurfaceZcm;
		});
	}

	void DebugCollectWaterfalls(uint32 WorldSeed, int32 TX0, int32 TX1, int32 TY0, int32 TY1, TArray<FDebugWaterfall>& OutWaterfalls)
	{
		OutWaterfalls.Reset();
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, tx, ty);
				if (!Tile.IsValid()) continue;
				const FHydroCell* const C = Tile->Cells.GetData();
				for (int32 li = 0; li < HCell; ++li)
				{
					for (int32 lj = 0; lj < HCell; ++lj)
					{
						const int32 a = li + QPad;
						const int32 b = lj + QPad;
						const FHydroCell& Cell = C[a * SDim + b];
						if (Cell.Type != static_cast<uint8>(EExoWaterBody::Waterfall) || Cell.RecDir < 0) continue;
						const int32 ra = a + DX8[Cell.RecDir];
						const int32 rb = b + DY8[Cell.RecDir];
						if (ra < 0 || rb < 0 || ra >= SDim || rb >= SDim) continue;
						const FHydroCell& R = C[ra * SDim + rb];
						if (!IsWaterType(R.Type)) continue;
						FDebugWaterfall W;
						W.GX = tx * HCell + li;
						W.GY = ty * HCell + lj;
						W.XCm = CellCentreX(W.GX);
						W.YCm = CellCentreY(W.GY);
						W.TopZcm = Cell.SurfaceZ;
						W.BottomZcm = R.SurfaceZ;
						W.DropCm = FMath::Max(0.0f, Cell.SurfaceZ - R.SurfaceZ);
						W.RegionId = Cell.RegionId;
						OutWaterfalls.Add(W);
					}
				}
			}
		}
	}

	// ------------------------------------------------------------------ Stage 5.2: rivers, sources, flow-cell info
	bool GetRiverCellInfo(uint32 WorldSeed, int32 GX, int32 GY, FExoRiverCellInfo& OutInfo)
	{
		OutInfo = FExoRiverCellInfo();
		const int32 TX = FloorDiv(GX, HCell);
		const int32 TY = FloorDiv(GY, HCell);
		const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, TX, TY);
		if (!Tile.IsValid())
		{
			return false;
		}
		const int32 li = GX - TX * HCell;
		const int32 lj = GY - TY * HCell;
		const int32 a = li + QPad;
		const int32 b = lj + QPad;
		const FHydroCell& C = Tile->Cells[a * SDim + b];
		if (!IsFlowType(C.Type))
		{
			return false;
		}
		OutInfo.GX = GX;
		OutInfo.GY = GY;
		OutInfo.Type = static_cast<EExoWaterBody>(C.Type);
		OutInfo.SurfaceZcm = C.SurfaceZ;
		OutInfo.DepthCm = C.Depth;
		OutInfo.WidthCm = 2.0f * C.Radius;
		OutInfo.SpeedCmS = C.Speed;
		OutInfo.RegionId = C.RegionId;
		OutInfo.SourceId = C.SourceId;
		OutInfo.bSourceHead = C.bIsSourceHead != 0;
		OutInfo.SourceGX = C.SourceGX;
		OutInfo.SourceGY = C.SourceGY;
		OutInfo.SourceSurfaceZcm = C.SourceHeadZcm;
		OutInfo.SourcePowerM3s = C.SourcePowerM3s;
		OutInfo.DischargeM3s = C.DischargeM3s;
		OutInfo.StepsToTerminus = C.TerminusSteps;
		OutInfo.DropToTerminusCm = C.HeadDropCm;
		OutInfo.SlopeCapacityCm = C.SlopeCapCm;
		OutInfo.RecGX = GX;
		OutInfo.RecGY = GY;
		OutInfo.RecType = EExoWaterBody::None;
		if (C.RecDir >= 0)
		{
			OutInfo.RecGX = GX + DX8[C.RecDir];
			OutInfo.RecGY = GY + DY8[C.RecDir];
			const int32 ra = a + DX8[C.RecDir];
			const int32 rb = b + DY8[C.RecDir];
			if (ra >= 0 && rb >= 0 && ra < SDim && rb < SDim)
			{
				OutInfo.RecType = static_cast<EExoWaterBody>(Tile->Cells[ra * SDim + rb].Type);
			}
		}
		return true;
	}

	void CollectRiverSourcesInBox(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FExoRiverSourceInfo>& OutSources)
	{
		OutSources.Reset();
		const double MinX = FMath::Min(BoxCm.Min.X, BoxCm.Max.X);
		const double MaxX = FMath::Max(BoxCm.Min.X, BoxCm.Max.X);
		const double MinY = FMath::Min(BoxCm.Min.Y, BoxCm.Max.Y);
		const double MaxY = FMath::Max(BoxCm.Min.Y, BoxCm.Max.Y);
		int32 TX0 = static_cast<int32>(std::floor(MinX / HTileCmD));
		int32 TX1 = static_cast<int32>(std::floor(MaxX / HTileCmD));
		int32 TY0 = static_cast<int32>(std::floor(MinY / HTileCmD));
		int32 TY1 = static_cast<int32>(std::floor(MaxY / HTileCmD));
		if (TX1 - TX0 > 24) { TX1 = TX0 + 24; }
		if (TY1 - TY0 > 24) { TY1 = TY0 + 24; }
		if (TX1 < TX0 || TY1 < TY0)
		{
			return;
		}
		TSet<int32> Seen;
		TArray<FExoRiverSourceInfo> Found;
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, tx, ty);
				if (!Tile.IsValid())
				{
					continue;
				}
				const FHydroCell* const C = Tile->Cells.GetData();
				for (int32 li = 0; li < HCell; ++li)
				{
					for (int32 lj = 0; lj < HCell; ++lj)
					{
						const FHydroCell& Cell = C[(li + QPad) * SDim + (lj + QPad)];
						if (!IsFlowType(Cell.Type) || Cell.bIsSourceHead == 0 || Cell.SourceId == 0)
						{
							continue;
						}
						const float HX = CellCentreX(Cell.SourceGX);
						const float HY = CellCentreY(Cell.SourceGY);
						if (HX < MinX || HX > MaxX || HY < MinY || HY > MaxY)
						{
							continue;
						}
						if (Seen.Contains(Cell.SourceId))
						{
							continue;
						}
						Seen.Add(Cell.SourceId);
						FExoRiverSourceInfo S;
						S.SourceId = Cell.SourceId;
						S.RegionId = Cell.RegionId;
						S.XCm = HX;
						S.YCm = HY;
						S.SurfaceZcm = Cell.SourceHeadZcm;
						S.PowerM3s = Cell.SourcePowerM3s;
						S.StepsToTerminus = static_cast<int32>(Cell.TerminusSteps);
						S.DropToTerminusCm = Cell.HeadDropCm;
						S.SlopeCapacityCm = Cell.SlopeCapCm;
						Found.Add(S);
					}
				}
			}
		}
		Found.Sort([](const FExoRiverSourceInfo& A, const FExoRiverSourceInfo& B)
		{
			if (A.XCm != B.XCm) { return A.XCm < B.XCm; }
			if (A.YCm != B.YCm) { return A.YCm < B.YCm; }
			return A.SourceId < B.SourceId;
		});
		OutSources = MoveTemp(Found);
	}

	void CollectRiversInBox(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FExoRiverMistSegment>& OutSegments)
	{
		OutSegments.Reset();
		const double MinX = FMath::Min(BoxCm.Min.X, BoxCm.Max.X);
		const double MaxX = FMath::Max(BoxCm.Min.X, BoxCm.Max.X);
		const double MinY = FMath::Min(BoxCm.Min.Y, BoxCm.Max.Y);
		const double MaxY = FMath::Max(BoxCm.Min.Y, BoxCm.Max.Y);
		if (!(MaxX >= MinX) || !(MaxY >= MinY))
		{
			return;
		}
		// One hydro-cell margin so segments starting just outside the box are still found.
		const double Margin = static_cast<double>(HCellCm);
		int32 TX0 = static_cast<int32>(std::floor((MinX - Margin) / HTileCmD));
		int32 TX1 = static_cast<int32>(std::floor((MaxX + Margin) / HTileCmD));
		int32 TY0 = static_cast<int32>(std::floor((MinY - Margin) / HTileCmD));
		int32 TY1 = static_cast<int32>(std::floor((MaxY + Margin) / HTileCmD));
		if (TX1 - TX0 > 24) { TX1 = TX0 + 24; }
		if (TY1 - TY0 > 24) { TY1 = TY0 + 24; }
		if (TX1 < TX0 || TY1 < TY0)
		{
			return;
		}
		TArray<FExoRiverMistSegment> Found;
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				const TSharedPtr<FHydroTile> Tile = GetTile(WorldSeed, tx, ty);
				if (!Tile.IsValid())
				{
					continue;
				}
				const FHydroCell* const C = Tile->Cells.GetData();
				for (int32 li = 0; li < HCell; ++li)
				{
					for (int32 lj = 0; lj < HCell; ++lj)
					{
						const int32 a = li + QPad;
						const int32 b = lj + QPad;
						const FHydroCell& Cell = C[a * SDim + b];
						if (!IsFlowType(Cell.Type) || Cell.Radius <= 1.0f)
						{
							continue;
						}
						const float P0x = (static_cast<float>(li) + 0.5f) * HCellCm + Cell.OffX;
						const float P0y = (static_cast<float>(lj) + 0.5f) * HCellCm + Cell.OffY;
						float P1x, P1y;
						const int32 ra = a + (Cell.RecDir >= 0 ? DX8[Cell.RecDir] : 0);
						const int32 rb = b + (Cell.RecDir >= 0 ? DY8[Cell.RecDir] : 0);
						const bool bRecIn = Cell.RecDir >= 0 && ra >= 0 && rb >= 0 && ra < SDim && rb < SDim;
						const FHydroCell* RecCell = bRecIn ? &C[ra * SDim + rb] : nullptr;
						if (RecCell && IsFlowType(RecCell->Type))
						{
							P1x = (static_cast<float>(li + DX8[Cell.RecDir]) + 0.5f) * HCellCm + RecCell->OffX;
							P1y = (static_cast<float>(lj + DY8[Cell.RecDir]) + 0.5f) * HCellCm + RecCell->OffY;
						}
						else if (RecCell && RecCell->Type == static_cast<uint8>(EExoWaterBody::Lake))
						{
							P1x = (static_cast<float>(li + DX8[Cell.RecDir]) + 0.5f) * HCellCm;
							P1y = (static_cast<float>(lj + DY8[Cell.RecDir]) + 0.5f) * HCellCm;
						}
						else
						{
							// Terminal pool: short stub along the tangent.
							const float Len = FMath::Max(Cell.Radius, 80.0f);
							P1x = P0x + Cell.TanX * Len;
							P1y = P0y + Cell.TanY * Len;
						}
						// Degenerate case: two adjacent smoothed cell centres can collapse onto the same
						// point (Laplacian smoothing). Emit a short stub along the flow direction instead
						// of a zero-length segment so mist targets always have a usable direction.
						if ((P1x - P0x) * (P1x - P0x) + (P1y - P0y) * (P1y - P0y) < 1.0f)
						{
							float Dx = Cell.DirX, Dy = Cell.DirY;
							const float DL = FMath::Sqrt(Dx * Dx + Dy * Dy);
							if (DL > 1.0e-5f) { Dx /= DL; Dy /= DL; } else { Dx = 1.0f; Dy = 0.0f; }
							const float Stub = FMath::Max(Cell.Radius, 100.0f);
							P1x = P0x + Dx * Stub;
							P1y = P0y + Dy * Stub;
						}
						const double Ox = static_cast<double>(tx) * HTileCmD;
						const double Oy = static_cast<double>(ty) * HTileCmD;
						const double SX0 = Ox + P0x;
						const double SY0 = Oy + P0y;
						const double SX1 = Ox + P1x;
						const double SY1 = Oy + P1y;
						const double BMinX = FMath::Min(SX0, SX1);
						const double BMaxX = FMath::Max(SX0, SX1);
						const double BMinY = FMath::Min(SY0, SY1);
						const double BMaxY = FMath::Max(SY0, SY1);
						if (BMaxX < MinX || BMinX > MaxX || BMaxY < MinY || BMinY > MaxY)
						{
							continue;
						}
						// Stage 5.4: the body id reported for a segment is taken from the authoritative
						// cell under its midpoint, so a segment that ends in the neighbouring tile reports
						// the same body id as GetRiverCellInfo at its midpoint (tile-seam safe).
						uint16 SegRegion = Cell.RegionId;
						{
							const int32 MGX = static_cast<int32>(std::floor((SX0 + SX1) * 0.5 / static_cast<double>(HCellCm)));
							const int32 MGY = static_cast<int32>(std::floor((SY0 + SY1) * 0.5 / static_cast<double>(HCellCm)));
							const int32 MTX = FloorDiv(MGX, HCell), MTY = FloorDiv(MGY, HCell);
							const TSharedPtr<FHydroTile> MTile = GetTile(WorldSeed, MTX, MTY);
							if (MTile.IsValid())
							{
								const int32 mli = MGX - MTX * HCell, mlj = MGY - MTY * HCell;
								const FHydroCell& MC = MTile->Cells[(mli + QPad) * SDim + (mlj + QPad)];
								if (IsFlowType(MC.Type))
								{
									SegRegion = MC.RegionId;
								}
							}
						}
						FExoRiverMistSegment Seg;
						Seg.StartCm = FVector2D(SX0, SY0);
						Seg.EndCm = FVector2D(SX1, SY1);
						Seg.WidthCm = 2.0f * Cell.Radius;
						Seg.SurfaceZcm = Cell.SurfaceZ;
						Seg.RegionId = SegRegion;
						Seg.Power = Cell.SourcePowerM3s;
						Found.Add(Seg);
					}
				}
			}
		}
		Found.Sort([](const FExoRiverMistSegment& A, const FExoRiverMistSegment& B)
		{
			if (A.StartCm.X != B.StartCm.X) { return A.StartCm.X < B.StartCm.X; }
			if (A.StartCm.Y != B.StartCm.Y) { return A.StartCm.Y < B.StartCm.Y; }
			if (A.EndCm.X != B.EndCm.X) { return A.EndCm.X < B.EndCm.X; }
			if (A.EndCm.Y != B.EndCm.Y) { return A.EndCm.Y < B.EndCm.Y; }
			return A.RegionId < B.RegionId;
		});
		OutSegments = MoveTemp(Found);
	}

	// ------------------------------------------------------------------ Stage 5.4: generation audit
	void DebugAuditRiverBlock(uint32 WorldSeed, int32 TX0, int32 TX1, int32 TY0, int32 TY1, FRiverAudit& Out)
	{
		Out = FRiverAudit();
		const TSharedPtr<FSeedState> SeedState = GetSeedState(WorldSeed);
		const FExoWorldGenerator& Gen = *SeedState->Generator;
		const uint8 LakeT = static_cast<uint8>(EExoWaterBody::Lake);

		// Tiles of the sampled block + one margin ring (cross-tile seam comparison).
		TMap<int64, TSharedPtr<FHydroTile>> Tiles;
		for (int32 ty = TY0 - 1; ty <= TY1 + 1; ++ty)
		{
			for (int32 tx = TX0 - 1; tx <= TX1 + 1; ++tx)
			{
				Tiles.Add(PackKey(tx, ty), GetTile(WorldSeed, tx, ty));
			}
		}
		auto OwningTile = [WorldSeed](int32 GX, int32 GY) -> TSharedPtr<FHydroTile>
		{
			return GetTile(WorldSeed, FloorDiv(GX, HCell), FloorDiv(GY, HCell));
		};
		auto CoreAt = [&OwningTile](int32 GX, int32 GY, FHydroCell& OutCell) -> bool
		{
			const TSharedPtr<FHydroTile> Tile = OwningTile(GX, GY);
			if (!Tile.IsValid())
			{
				return false;
			}
			const int32 TX = FloorDiv(GX, HCell), TY = FloorDiv(GY, HCell);
			const int32 li = GX - TX * HCell, lj = GY - TY * HCell;
			OutCell = Tile->Cells[(li + QPad) * SDim + (lj + QPad)];
			return true;
		};
		auto InBlock = [TX0, TX1, TY0, TY1](int32 GX, int32 GY)
		{
			return GX >= TX0 * HCell && GX < (TX1 + 1) * HCell && GY >= TY0 * HCell && GY < (TY1 + 1) * HCell;
		};
		auto IsLakeAt = [&CoreAt, LakeT](int32 GX, int32 GY) -> bool
		{
			FHydroCell Tmp;
			return CoreAt(GX, GY, Tmp) && Tmp.Type == LakeT;
		};
		auto IsLakeFringe = [&IsLakeAt](int32 GX, int32 GY) -> bool
		{
			if (IsLakeAt(GX, GY)) { return true; }
			for (int32 dy = -1; dy <= 1; ++dy)
			{
				for (int32 dx = -1; dx <= 1; ++dx)
				{
					if ((dx != 0 || dy != 0) && IsLakeAt(GX + dx, GY + dy)) { return true; }
				}
			}
			return false;
		};

		struct FAuditFlow { int32 GX, GY, TileX, TileY, LI, LJ; FHydroCell C; };
		std::vector<FAuditFlow> Flows;
		for (int32 ty = TY0; ty <= TY1; ++ty)
		{
			for (int32 tx = TX0; tx <= TX1; ++tx)
			{
				const TSharedPtr<FHydroTile>* TilePtr = Tiles.Find(PackKey(tx, ty));
				if (!TilePtr || !TilePtr->IsValid()) { continue; }
				const FHydroTile& Tile = **TilePtr;
				for (int32 li = 0; li < HCell; ++li)
				{
					for (int32 lj = 0; lj < HCell; ++lj)
					{
						const FHydroCell& C = Tile.Cells[(li + QPad) * SDim + (lj + QPad)];
						if (!IsFlowType(C.Type)) { continue; }
						FAuditFlow F;
						F.GX = tx * HCell + li; F.GY = ty * HCell + lj;
						F.TileX = tx; F.TileY = ty; F.LI = li; F.LJ = lj; F.C = C;
						Flows.push_back(F);
					}
				}
			}
		}

		for (const FAuditFlow& F : Flows)
		{
			const FHydroCell& C = F.C;
			const int32 GX = F.GX, GY = F.GY;
			const float SC = C.SurfaceZ;
			const TSharedPtr<FHydroTile> Tile = OwningTile(GX, GY);
			const FHydroTile& TG = *Tile; // tile-local consistent view (core + QPad ring)
			const int32 Li = F.LI, Lj = F.LJ;
			++Out.FlowCells;
			if (C.Type == static_cast<uint8>(EExoWaterBody::Stream)) { ++Out.StreamCells; }
			else if (C.Type == static_cast<uint8>(EExoWaterBody::River)) { ++Out.RiverCells; }
			else if (C.Type == static_cast<uint8>(EExoWaterBody::Waterfall)) { ++Out.WaterfallCells; }

			auto TileLocal = [&TG, Li, Lj](int32 dx, int32 dy, FHydroCell& OutCell) -> bool
			{
				const int32 a = Li + dx + QPad, b = Lj + dy + QPad;
				if (a < 0 || b < 0 || a >= SDim || b >= SDim) { return false; }
				OutCell = TG.Cells[a * SDim + b];
				return true;
			};

			// upstream contributors (tile view)
			int32 UpCount = 0;
			for (int32 k = 0; k < 8; ++k)
			{
				FHydroCell N;
				if (TileLocal(DX8[k], DY8[k], N) && IsFlowType(N.Type) && N.RecDir >= 0
					&& DX8[k] + DX8[N.RecDir] == 0 && DY8[k] + DY8[N.RecDir] == 0)
				{
					++UpCount;
				}
			}
			if (UpCount >= 2) { ++Out.Confluences; }

			// receiver (tile view) + cross-tile seam comparison with the owning tile's core cell
			if (C.RecDir >= 0)
			{
				const int32 dx = DX8[C.RecDir], dy = DY8[C.RecDir];
				const int32 RX = GX + dx, RY = GY + dy;
				FHydroCell R;
				if (TileLocal(dx, dy, R))
				{
					const bool bIn = InBlock(RX, RY);
					if (!bIn) { ++Out.ReceiversEdge; }
					const bool bCross = (F.LI + dx < 0 || F.LI + dx >= HCell || F.LJ + dy < 0 || F.LJ + dy >= HCell);
					if (bCross)
					{
						++Out.CrossTileLinks;
						FHydroCell RC;
						if (CoreAt(RX, RY, RC) && (RC.Type != R.Type || FMath::Abs(RC.SurfaceZ - R.SurfaceZ) > 1.0f))
						{
							++Out.CrossTileMismatch;
							if (Out.Details.Num() < 30)
							{
								Out.Details.Add(FString::Printf(TEXT("cross-tile copy (%d,%d)->(%d,%d): ring type %d surf %.1f vs core type %d surf %.1f"), GX, GY, RX, RY, static_cast<int32>(R.Type), R.SurfaceZ, static_cast<int32>(RC.Type), RC.SurfaceZ));
							}
						}
					}
					if (R.Type == LakeT)
					{
						++Out.ReceiversLake;
						++Out.LakeEntryLinks;
						const float Margin = SC - R.SurfaceZ;
						Out.MinLakeEntryMarginCm = FMath::Min(Out.MinLakeEntryMarginCm, Margin);
						if (Margin < -0.05f) { ++Out.LakeEntryBelowLake; }
					}
					else if (IsFlowType(R.Type))
					{
						++Out.ReceiversFlow;
						++Out.FlowLinks;
						const float Drop = SC - R.SurfaceZ;
						Out.MinLinkDropCm = FMath::Min(Out.MinLinkDropCm, Drop);
						if (Drop < -1.0f)
						{
							++Out.UphillLinks;
							Out.MaxLinkRiseCm = FMath::Max(Out.MaxLinkRiseCm, -Drop);
						}
						if (Drop < MinStepDropCm * 0.5f) { ++Out.FlatLinks; }
					}
					else
					{
						++Out.ReceiversNone;
						if (Out.Details.Num() < 30)
						{
							Out.Details.Add(FString::Printf(TEXT("hanging receiver (%d,%d)->(%d,%d) ring type %d"), GX, GY, RX, RY, static_cast<int32>(R.Type)));
						}
					}
				}
			}

			// bank ring (8 neighbours + perpendicular pair): dry, non-channel, non-lake-fringe ground >= S + BankClearance
			const float DirX = C.DirX, DirY = C.DirY;
			int32 PerpIdx[2] = { -1, -1 };
			{
				float BestP = -1.0e9f, BestM = 1.0e9f;
				for (int32 k = 0; k < 8; ++k)
				{
					const float Dot = (static_cast<float>(DX8[k]) * (-DirY) + static_cast<float>(DY8[k]) * DirX) / KDist8[k];
					if (Dot > BestP) { BestP = Dot; PerpIdx[0] = k; }
					if (Dot < BestM) { BestM = Dot; PerpIdx[1] = k; }
				}
			}
			for (int32 dy = -1; dy <= 1; ++dy)
			{
				for (int32 dx = -1; dx <= 1; ++dx)
				{
					if (dx == 0 && dy == 0) { continue; }
					const int32 NGX = GX + dx, NGY = GY + dy;
					if (IsLakeFringe(NGX, NGY)) { continue; }
					FHydroCell N;
					if (CoreAt(NGX, NGY, N) && IsFlowType(N.Type)) { continue; }
					const float NX = CellCentreX(NGX), NY = CellCentreY(NGY);
					if (SampleColumn(WorldSeed, NX, NY).Type != EExoWaterBody::None) { continue; }
					const float Ground = GetCarvedGroundHeightCm(WorldSeed, NX, NY);
					const float Clear = Ground - SC;
					++Out.RingChecks;
					Out.MinRingClearanceCm = FMath::Min(Out.MinRingClearanceCm, Clear);
					if (Clear < BankClearanceCm - 0.5f)
					{
						++Out.RingViolations;
						if (Out.RingViolations <= 6 && Out.Details.Num() < 30)
						{
							Out.Details.Add(FString::Printf(TEXT("bank ring (%d,%d) type %d surf %.1f -> (%d,%d) ground %.1f clearance %.2f"), GX, GY, static_cast<int32>(C.Type), SC, NGX, NGY, Ground, Clear));
						}
					}
					for (int32 s = 0; s < 2; ++s)
					{
						const int32 k = PerpIdx[s];
						if (k >= 0 && DX8[k] == dx && DY8[k] == dy)
						{
							++Out.PerpChecks;
							Out.MinPerpClearanceCm = FMath::Min(Out.MinPerpClearanceCm, Clear);
							if (Clear < BankClearanceCm - 0.5f) { ++Out.PerpViolations; }
						}
					}
				}
			}

			// spill neighbourhood: natural terrain of every non-lake hydro cell within +/- SpillCells
			for (int32 dy = -SpillCells; dy <= SpillCells; ++dy)
			{
				for (int32 dx = -SpillCells; dx <= SpillCells; ++dx)
				{
					const int32 PGX = GX + dx, PGY = GY + dy;
					if (IsLakeAt(PGX, PGY)) { continue; }
					const float Hn = Gen.GetHeightCm(CellCentreX(PGX), CellCentreY(PGY));
					const float Margin = Hn - SC;
					++Out.SpillChecks;
					Out.MinSpillMarginCm = FMath::Min(Out.MinSpillMarginCm, Margin);
					if (Margin < 0.0f) { ++Out.SpillViolations; }
				}
			}

			// dry 1 m columns around the cell: carved ground never below the local water surface
			// (reference = lowest surface among the flow cells within +/- 2 hydro cells, i.e. every
			// channel whose carve band can reach a column of this cell)
			if (!IsLakeFringe(GX, GY))
			{
				float Ref = SC;
				bool bSteepNearby = false;
				for (int32 dy = -2; dy <= 2; ++dy)
				{
					for (int32 dx = -2; dx <= 2; ++dx)
					{
						if (dx == 0 && dy == 0) { continue; }
						FHydroCell R2;
						if (CoreAt(GX + dx, GY + dy, R2) && IsFlowType(R2.Type))
						{
							Ref = FMath::Min(Ref, R2.SurfaceZ);
							if (R2.RecDir >= 0)
							{
								FHydroCell R2R;
								if (CoreAt(GX + dx + DX8[R2.RecDir], GY + dy + DY8[R2.RecDir], R2R) && (IsFlowType(R2R.Type) || R2R.Type == LakeT))
								{
									Ref = FMath::Min(Ref, R2R.SurfaceZ); // downstream end of the band reaches this column too
									if ((R2.SurfaceZ - R2R.SurfaceZ) > 100.0f)
									{
										bSteepNearby = true; // waterfall / steep chute: the local water surface drops >= 1 m along the link
									}
								}
							}
						}
					}
				}
				for (int32 col = 0; col < 8 && !bSteepNearby; ++col)
				{
					for (int32 row = 0; row < 8; ++row)
					{
						const float PX = static_cast<float>(GX) * HCellCm + 50.0f + 100.0f * static_cast<float>(col);
						const float PY = static_cast<float>(GY) * HCellCm + 50.0f + 100.0f * static_cast<float>(row);
						if (SampleColumn(WorldSeed, PX, PY).Type != EExoWaterBody::None) { continue; }
						const float Ground = GetCarvedGroundHeightCm(WorldSeed, PX, PY);
						const float Margin = Ground - Ref;
						++Out.ColChecks;
						Out.MinColMarginCm = FMath::Min(Out.MinColMarginCm, Margin);
						// 5 cm sub-cell tolerance: the ceiling is built from 8 m cell centres + 16 footprint
						// edge rays, so a continuous height-field micro dip of a few cm between samples is allowed.
						if (Margin < -5.0f)
						{
							++Out.ColViolations;
							if (Out.ColViolations <= 6 && Out.Details.Num() < 30)
							{
								Out.Details.Add(FString::Printf(TEXT("dry column (%.0f,%.0f) margin %.2f cm near (%d,%d) surf %.1f ref %.1f"), PX, PY, Margin, GX, GY, SC, Ref));
							}
						}
					}
				}
			}
		}

		// ---- local watershed window (+/- BasinWindowCells around the head, bounded rule)
		auto AuditWindow = [&Gen](int32 GX, int32 GY, float HHead, float& OutMaxH) -> float
		{
			int32 Below = 0, Total = 0;
			float Mx = HHead;
			for (int32 dy = -BasinWindowCells; dy <= BasinWindowCells; ++dy)
			{
				for (int32 dx = -BasinWindowCells; dx <= BasinWindowCells; ++dx)
				{
					const float Hn = Gen.GetHeightCm(CellCentreX(GX + dx), CellCentreY(GY + dy));
					++Total;
					if (Hn < HHead - 1.0f) { ++Below; }
					Mx = FMath::Max(Mx, Hn);
				}
			}
			OutMaxH = Mx;
			return Total > 0 ? static_cast<float>(Below) / static_cast<float>(Total) : 0.0f;
		};

		// ---- source heads in the sampled tiles: upland criteria, reach drop and termination
		for (const FAuditFlow& F : Flows)
		{
			const FHydroCell& C = F.C;
			if (C.bIsSourceHead == 0 || C.SourceId == 0) { continue; }
			const int32 GX = F.GX, GY = F.GY;
			++Out.SourceHeads;
			const float HHead = Gen.GetHeightCm(CellCentreX(GX), CellCentreY(GY));
			float LocalMax = HHead;
			const float Frac = AuditWindow(GX, GY, HHead, LocalMax);
			Out.MinSourceBasinFrac = FMath::Min(Out.MinSourceBasinFrac, Frac);
			if (Frac < AuditBasinMinFrac - 0.005f)
			{
				++Out.SourceBasinViolations;
				if (Out.Details.Num() < 30) { Out.Details.Add(FString::Printf(TEXT("source basin frac (%d,%d) %.3f"), GX, GY, Frac)); }
			}
			bool bAdjLake = false;
			for (int32 k = 0; k < 8 && !bAdjLake; ++k)
			{
				if (IsLakeAt(GX + DX8[k], GY + DY8[k])) { bAdjLake = true; }
			}
			if (bAdjLake) { ++Out.SourceAdjacentLake; }
			const float Relief = LocalMax - HHead;
			Out.MinSourceReliefCm = FMath::Min(Out.MinSourceReliefCm, FMath::Min(Relief, C.UpReliefCm > 0.0f ? C.UpReliefCm : Relief));
			if (C.UpReliefCm < SourceHillReliefCm - 0.5f) { ++Out.SourceLowRelief; }
			{
				int32 UpFlow = 0;
				for (int32 k = 0; k < 8; ++k)
				{
					FHydroCell N;
					if (CoreAt(GX + DX8[k], GY + DY8[k], N) && IsFlowType(N.Type) && N.RecDir >= 0
						&& GX + DX8[k] + DX8[N.RecDir] == GX && GY + DY8[k] + DY8[N.RecDir] == GY)
					{
						++UpFlow;
					}
				}
				if (UpFlow > 0) { ++Out.SourceWithUpstreamFlow; }
			}
			// trace the reach downstream through authoritative tile cores until lake / block edge / seam
			bool bReachHigher = false;
			bool bMerge = false;
			bool bSeam = false;
			int32 EndKind = 3; // 1 lake, 2 edge, 3 seam/broken
			float TermSurf = C.SurfaceZ - C.HeadDropCm;   // fallback: stored drop to the tile's grid terminus
			{
				int32 CGX = GX, CGY = GY;
				FHydroCell CC = C;
				for (int32 Step = 0; Step < 20000; ++Step)
				{
					if (CC.RecDir < 0) { EndKind = 2; TermSurf = CC.SurfaceZ; break; }
					const int32 NX = CGX + DX8[CC.RecDir], NY = CGY + DY8[CC.RecDir];
					if (!InBlock(NX, NY)) { EndKind = 2; TermSurf = CC.SurfaceZ; break; }
					FHydroCell N;
					if (!CoreAt(NX, NY, N)) { EndKind = 3; bSeam = true; break; }
					if (N.Type == LakeT) { EndKind = 1; TermSurf = N.SurfaceZ; break; }
					if (!IsFlowType(N.Type)) { EndKind = 3; bSeam = true; break; }
					if (N.SurfaceZ > C.SurfaceZ + 1.0f) { bReachHigher = true; }
					if (!bMerge)
					{
						int32 Other = 0;
						for (int32 k = 0; k < 8; ++k)
						{
							const int32 QX = NX + DX8[k], QY = NY + DY8[k];
							if (QX == CGX && QY == CGY) { continue; }
							FHydroCell Q;
							if (CoreAt(QX, QY, Q) && IsFlowType(Q.Type) && Q.RecDir >= 0 && QX + DX8[Q.RecDir] == NX && QY + DY8[Q.RecDir] == NY)
							{
								++Other;
							}
						}
						if (Other > 0)
						{
							bMerge = true;
							if (N.DischargeM3s + 1.0e-5f < CC.DischargeM3s) { ++Out.SourceEndMergeNotBigger; }
						}
					}
					CC = N; CGX = NX; CGY = NY;
				}
			}
			if (bReachHigher) { ++Out.SourceReachHigherThanHead; }
			// drop from the source surface to its hydrology terminus (lake level or the grid-exit cell
			// where the reach leaves its tile compute grid; stored as HeadDropCm by the tile build)
			const float Drop = C.HeadDropCm;
			Out.MinSourceDropCm = FMath::Min(Out.MinSourceDropCm, Drop);
			if (Drop < MinSourceDropCm - 1.0f)
			{
				++Out.SourceDropViolations;
				if (Out.Details.Num() < 30) { Out.Details.Add(FString::Printf(TEXT("source drop (%d,%d) %.1f cm (seam %d end %d stored %.1f)"), GX, GY, Drop, bSeam ? 1 : 0, EndKind, C.HeadDropCm)); }
			}
			if (Drop <= 0.0f) { ++Out.SourcePathZeroDrop; }
			Out.MinSourcePathDropCm = FMath::Min(Out.MinSourcePathDropCm, Drop);
			if (bMerge) { ++Out.SourceEndMerge; }
			else if (EndKind == 1) { ++Out.SourceEndLake; }
			else if (EndKind == 2) { ++Out.SourceEndEdge; }
			else if (bSeam) { ++Out.SourceEndSeam; }
			else { ++Out.SourceEndHanging; }
		}
	}
}
