#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ============================================================================
// ExoWaterSimCore.h  -  Stage 3 water engine, pure C++ core (no Unreal headers).
//
// This header contains the complete sparse volumetric water simulation used by
// UExoWaterSubsystem (ExoWaterSimulation.cpp) and by the offline harness
// (Tools/WaterHarness/WaterHarness.cpp). Keeping the algorithm free of Unreal
// types makes it directly testable: the harness links ONLY this header.
//
// Model
// -----
//  * 1 m cube cells on the integer-metre lattice, Z up, cm units.
//  * A water cell stores a volume in cm^3 (0..1e6), which is equivalent to a
//    free-surface head  H = OriginZ + Volume / 10000  (cm).  fill = Vol / 1e6.
//  * The world is split into 32 m chunk columns. Only chunk columns around the
//    focus are "active". An active column is a dense grid of cells
//    (32 x 32 x Layers) stored in a pooled array. The vertical range is
//    computed by the host via ComputeColumnRange: terrain range [H-Below,
//    H+Above] UNION the full baseline water body of the column (surface +
//    margin above, bed + margin below, depth capped at WaterDepthCapCm, at most
//    MaxLayersPerColumn layers). It never depends on focus Z, so diving or
//    swimming cannot truncate a deep lake.
//  * "Fluent" working set (key-sorted vector -> deterministic edge order):
//    partial water cells (0 < Volume < full) and non-full air neighbours of
//    water cells (frontier), plus border cells facing a horizontal reservoir.
//    Full water cells (typically the deep body of a lake) are DORMANT: not in
//    the fluent set. An edge between two fluent cells is owned by the lower-key
//    cell (+X/+Y/+Z sweep); an edge touching a non-fluent (dormant or solid)
//    neighbour is processed from the fluent side in any direction. A dormant
//    cell that loses water joins the fluent set. This keeps a 40 m deep lake
//    O(surface) per step instead of O(depth x 1024).
//  * Conservative pair-wise (Gauss-Seidel) flux:
//        dh   = H(A) - H(B)
//        dv   = clamp(beta * A_cell * |dh|, 0, min(VolDonor, FreeReceiver, Cap))
//        beta = Relaxation * Rate * dt   (clamped for stability)
//    Horizontal: RateH = 3.5 /s (beta ~ 0.19 at defaults) - stable for 3D GS.
//    Vertical:   RateV = 7.0 /s (beta ~ 0.385) - gravity driven, only downward
//                is possible with a per-cell free surface.
//    Boundary:   RateB = 3.6 /s (beta ~ 0.20) - fixed-head reservoir exchange.
//  * Horizontal out-of-grid neighbours are walls (no baseline water) or
//    fixed-head reservoirs at their baseline hydrology surface. Vertical
//    out-of-grid neighbours are ALWAYS walls: the column range already covers
//    the whole water body, so a vertical "reservoir" could only be a truncation
//    artefact (draining a full cell into the same lake below / fake inflow at
//    the top edge).
//  * A column sleeps after SleepQuietSteps steps with < 10 cm^3 of movement;
//    sleeping columns are skipped except for edges touching an awake column.
//  * Mass ledger (double): Error = Initial + Inflow - Outflow - Current.
//    Every transfer moves volume in double precision so the error stays at
//    floating-point round-off (~1e-9 cm^3).
//
// Complexity per Step: O(F) where F = number of fluent cells; each fluent cell
// inspects 6 neighbours (dense-grid lookups; boundary baseline lookups are
// cached per cell/direction).
// ============================================================================

namespace ExoWaterCore
{
	// Explicit std:: using-declarations: keeps the header independent of whether the toolchain
	// also exposes the fixed-width integer types in the global namespace.
	using std::int32_t;
	using std::uint8_t;
	using std::uint16_t;
	using std::uint32_t;
	using std::uint64_t;
	using std::size_t;

	// ------------------------------------------------------------------ constants
	constexpr double CellSizeCm = 100.0;
	constexpr double CellAreaCm2 = 10000.0;   // 100 cm x 100 cm
	constexpr double CellVolumeCm3 = 1000000.0;
	constexpr double VolumeEpsilonCm3 = 1.0;  // "changed" / trim epsilon (cm^3)
	constexpr int32_t ChunkCells = 32;        // cells per 32 m chunk column edge
	constexpr int32_t MaxLayersPerColumn = 64;

	// Vertical-range extension for baseline water bodies (deep lakes / rivers).
	// A column that contains baseline water always covers [water surface + above margin .. bed - below margin]
	// so the surface, the full water column and the basin bed are inside the active grid.
	constexpr double WaterDepthCapCm = 4200.0;        // deepest water column materialised below its surface (42 m)
	constexpr double WaterSurfaceMarginMinCm = 150.0; // minimum air layers above the water surface
	constexpr double WaterSurfaceMarginMaxCm = 600.0; // cap of the AboveCm setting used for the water margin
	constexpr double WaterBedMarginMinCm = 400.0;     // minimum layers below the water bed
	constexpr double WaterBedMarginMaxCm = 1200.0;    // cap of the BelowCm setting used for the water margin

	// Direction order used everywhere: 0:+X 1:-X 2:+Y 3:-Y 4:+Z 5:-Z.
	// Internal edges are processed by a fluent cell: for pairs where both cells are fluent only the
	// lower-key cell processes the +X/+Y/+Z edge; an edge touching a non-fluent ("dormant" full
	// water) cell is processed from the fluent side in whichever direction it lies.
	constexpr int32_t DirDX[6] = { 1, -1, 0, 0, 0, 0 };
	constexpr int32_t DirDY[6] = { 0, 0, 1, -1, 0, 0 };
	constexpr int32_t DirDZ[6] = { 0, 0, 0, 0, 1, -1 };

	/** World-Z extent of one active 32 m column (before the layer-count clamp). */
	struct FColumnRange
	{
		double BottomZcm = -800.0;
		double TopZcm = 200.0;
	};

	/**
	 * Computes the vertical range of one column.
	 *  - Land columns (no baseline water): [H - BelowCm, H + AboveCm] around the terrain height H.
	 *  - Water columns: union of the terrain range and the baseline water body interval
	 *    [max(bed, surface - WaterDepthCapCm) - bedMargin, surface + surfaceMargin], where the
	 *    margins are the Above/Below settings clamped to [150..600] / [400..1200].
	 *    The whole water interval is always kept; terrain-only extents are trimmed first so the range
	 *    never exceeds MaxLayersPerColumn layers (64).
	 */
	inline FColumnRange ComputeColumnRange(double TerrainHeightCm, int32_t AboveCm, int32_t BelowCm, bool bHasWater, double WaterSurfaceZcm, double WaterBedZcm)
	{
		const double Above = static_cast<double>(AboveCm);
		const double Below = static_cast<double>(std::max(0, BelowCm));
		double Top = TerrainHeightCm + Above;
		double Bottom = TerrainHeightCm - Below;
		if (bHasWater && WaterSurfaceZcm > -1.0e8)
		{
			const double SurplusAbove = std::clamp(Above, WaterSurfaceMarginMinCm, WaterSurfaceMarginMaxCm);
			const double SurplusBelow = std::clamp(Below, WaterBedMarginMinCm, WaterBedMarginMaxCm);
			const double Bed = std::min(WaterBedZcm, WaterSurfaceZcm);
			const double EffectiveBed = std::max(Bed, WaterSurfaceZcm - WaterDepthCapCm);
			const double WTop = WaterSurfaceZcm + SurplusAbove;
			const double WBottom = EffectiveBed - SurplusBelow;
			Top = std::max(Top, WTop);
			Bottom = std::min(Bottom, WBottom);
			// (MaxLayersPerColumn - 1) cells of span guarantee at most MaxLayersPerColumn layers after
			// the floor(Z / 100) rounding.
			const double SpanCap = static_cast<double>(MaxLayersPerColumn - 1) * CellSizeCm;
			if (Top - Bottom > SpanCap)
			{
				// Keep the entire water interval; drop terrain-only extents first.
				Bottom = std::max(Bottom, Top - SpanCap);
				if (Bottom > WBottom)
				{
					Bottom = WBottom;
					Top = Bottom + SpanCap;
				}
				Top = std::max(Top, WTop);
			}
		}
		return FColumnRange{ Bottom, Top };
	}

	inline int32_t FloorDiv32(int32_t V)
	{
		return V >= 0 ? V / 32 : -(((-V) + 31) / 32);
	}

	// EExoWaterBody values (ExoWaterTypes.h): None=0, Stream=1, River=2, Lake=3, Waterfall=4.
	inline bool IsFlowBodyType(uint8_t T) { return T == 1 || T == 2 || T == 4; }
	inline bool IsLakeBodyType(uint8_t T) { return T == 3; }

	// ------------------------------------------------------------------ keys
	struct FCellKey
	{
		int32_t X = 0;
		int32_t Y = 0;
		int32_t Z = 0;
		bool operator==(const FCellKey& O) const { return X == O.X && Y == O.Y && Z == O.Z; }
		bool operator!=(const FCellKey& O) const { return !(*this == O); }
		bool operator<(const FCellKey& O) const { return X != O.X ? X < O.X : (Y != O.Y ? Y < O.Y : Z < O.Z); }
	};

	struct FCellKeyHash
	{
		size_t operator()(const FCellKey& K) const
		{
			uint64_t H = static_cast<uint64_t>(static_cast<uint32_t>(K.X)) * 73856093ull
				^ static_cast<uint64_t>(static_cast<uint32_t>(K.Y)) * 19349663ull
				^ static_cast<uint64_t>(static_cast<uint32_t>(K.Z)) * 83492791ull;
			H ^= H >> 33;
			H *= 0xff51afd7ed558ccdull;
			H ^= H >> 33;
			H *= 0xc4ceb9fe1a85ec53ull;
			H ^= H >> 33;
			return static_cast<size_t>(H);
		}
	};

	// Chunk coordinates reuse the cell key (X,Y,Z in 32 m chunks).
	using FChunkKey = FCellKey;

	inline FChunkKey ChunkOf(const FCellKey& K)
	{
		return FChunkKey{ FloorDiv32(K.X), FloorDiv32(K.Y), FloorDiv32(K.Z) };
	}

	inline FCellKey MakeCellKey(int32_t X, int32_t Y, int32_t Z)
	{
		return FCellKey{ X, Y, Z };
	}

	inline double CellBottomZ(int32_t CellZ)
	{
		return static_cast<double>(CellZ) * CellSizeCm;
	}

	// ------------------------------------------------------------------ tuning
	struct FTuning
	{
		// --- driven by FExoWaterSimSettings in the Unreal adapter
		double Dt = 0.10;                       // fixed step seconds
		double Relaxation = 0.55;               // under-relaxation 0..1
		double HeadEpsilonCm = 0.05;            // dead-band on |dh|
		double MinFillToKeep = 0.0005;          // effective trim threshold = min(MinFillToKeep*1e6, 1 cm^3)
		double VelocitySmoothing = 0.35;        // 0..1, larger = faster response
		double MaxFlowSpeedCmS = 600.0;
		bool bGravity = true;

		// --- conductances (s^-1 = cm/s per cm of head).
		// Stability of the pair-wise Gauss-Seidel sweep requires
		// beta = Relaxation * Rate * Dt < 0.5 (1D pair); for the 6-neighbour 3D
		// sweep we clamp to the BetaMax values below (chosen with ~25% margin).
		double RateHorizontal = 3.5;            // beta_h = 0.1925 at defaults
		double RateVertical = 7.0;              // beta_v = 0.385
		double RateBoundary = 3.6;              // beta_b = 0.198
		double BetaMaxH = 0.22;
		double BetaMaxV = 0.42;
		double BetaMaxB = 0.35;

		// --- per-edge transfer caps as fraction of one cell volume per step
		double MaxHorizontalTransferFrac = 0.5;
		double MaxVerticalTransferFrac = 1.0;
		double MaxBoundaryTransferFrac = 0.5;

		// --- waterfall classification
		double WaterfallMinFluxCm3 = 0.02 * CellVolumeCm3; // per-step vertical transfer counted as "significant"
		double WaterfallLateralHeadCm = 80.0;              // lateral spill head drop into an empty cell

		// --- Stage 5.2 rivers: bank freeboard confinement + source inflow
		// Lateral flux out of a baseline channel cell (Stream/River/Waterfall) into a non-channel,
		// non-lake neighbour is blocked unless the donor water surface exceeds
		//   bankCrest(neighbour) + BankOverflowHeadCm,  bankCrest = groundHeight(neighbour) + BankFreeboardCm.
		double BankFreeboardCm = 25.0;
		double BankOverflowHeadCm = 30.0;
		// Stage 5.2 source inflow (pressure-capped, self-regulating):
		//  - Normal operation: the source is a constant-head inlet at BaseSurfaceZcm +
		//    SourceNormalHeadCm. Per step it injects min(Power * 1e6 * dt, BetaH * A *
		//    SourceNormalHeadCm, (capHead - columnHead) * A): the source pool never rises more than
		//    SourceNormalHeadCm above its baseline surface, so the inflow automatically throttles to
		//    the local channel conveyance and the river stays inside its banks (no meadow flooding).
		//  - Backwater / dam: if the source column is at its normal cap and injects nothing for
		//    SourceBoostStagnantSteps consecutive steps (only possible when the downstream reach is
		//    blocked), the source switches to boost mode: full pressure up to MaxHeadCm (bank crest +
		//    overflow + margin). The backed-up reach then rises above its banks and floods naturally
		//    (mass-conserving) until the blockage is removed and the column falls back below
		//    BaseSurfaceZcm + SourceBoostReleaseCm.
		double SourceNormalHeadCm = 10.0;
		int32_t SourceBoostStagnantSteps = 8;
		double SourceBoostReleaseCm = 4.0;

		// --- Stage 5.9 flow physics (slope acceleration, rapids/aeration, plunge turbulence)
		double GravityCmS2 = 980.0;             // gravity (cm/s^2) used by energy-slope / impact speeds
		// Steep-slope ("скаты") kinematic speed: v = SlopeSpeedFactor * sqrt(2 g dh_down), where dh_down is the
		// head drop to the steepest lower horizontal neighbour (cm). Applied as an excess over the flux velocity.
		double SlopeSpeedFactor = 0.42;
		double SlopeMinDropCm = 0.15;           // drops below this do not drive the energy-slope speed
		double ConstrictionBoost = 0.35;        // extra speed factor when 2+ wall neighbours squeeze the flow
		double SheetRunoffBoost = 0.40;         // extra speed factor for thin sheets (fill < 0.5) on a slope
		// Aeration / foam / turbulence (0..1): from slope drop and Froude-like speed, waterfall/plunge sources.
		double AerationDropStartCm = 8.0;
		double AerationDropFullCm = 35.0;
		double AerationSpeedStartCmS = 140.0;
		double AerationSpeedFullCmS = 420.0;
		double AerationDecaySeconds = 1.2;      // exponential decay time constant of plunge/rapids aeration
		double PlungeAeration = 1.0;            // aeration injected into the plunge pool cell (decays)
		double RapidsAerationThreshold = 0.45;  // CF_Rapids marks cells at/above this aeration
		double MinImpactSpeedCmS = 90.0;        // impact speed below this is not recorded
		double MaxImpactSpeedCmS = 1600.0;      // cap for impact speed (cm/s)
		// Steepest-descent direction search uses the 4 horizontal neighbours (deterministic order +X,-X,+Y,-Y).
		double RenderQuantumCm3 = 1.0;          // (reserved) kept for compatibility

		// --- sleeping
		int32_t SleepQuietSteps = 6;
		double SleepChangeThresholdCm3 = 10.0;

		// --- dirtiness / events
		double DeltaEpsilonCm3 = 1.0;            // |Vol - baseline| above this is a delta record
		double DeltaSyncStepCm3 = 250.0;         // throttled DeltaVolumes writes during motion
		double RenderDeltaThresholdCm3 = 0.5;    // net per-step change that marks a render chunk dirty
		double EventCellThresholdCm3 = 20000.0;  // 0.02 m^3: cell delta events threshold
	};

	// ------------------------------------------------------------------ Stage 5.3 watertight construction
	//
	// Construction occupancy is sampled per 1 m water cell on a 4x4x4 grid of 25 cm sub-voxels:
	//   bit index = sx + 4*sy + 16*sz   (sx/sy/sz in 0..3 relative to the cell min corner).
	//  - A cell is construction-solid when >= 32 of its 64 sub-voxels are occupied: it holds no
	//    water and acts like a barrier (CF_ConSolid).
	//  - A face between two adjacent cells is a 4x4 grid of 25 cm x 25 cm sub-squares. A sub-square
	//    is blocked when ANY of the 4 sub-voxels of either cell along the face normal is occupied.
	//    The face is passable only when the open sub-squares contain a fully open 2x2 block (a
	//    >= 0.5 m x 0.5 m opening); 0.25 m slits, single missing 0.25 m blocks and any smaller gap
	//    are sealed. When passable, conductivity is scaled by openSubSquares / 16.
	inline uint16_t ProjectConstructionFace(uint64_t Mask, int32_t Axis)
	{
		uint16_t Out = 0;
		for (int32_t S0 = 0; S0 < 4; ++S0)
		{
			for (int32_t S1 = 0; S1 < 4; ++S1)
			{
				bool bBlocked = false;
				for (int32_t N = 0; N < 4 && !bBlocked; ++N)
				{
					int32_t sx, sy, sz;
					if (Axis == 0) { sx = N; sy = S0; sz = S1; }
					else if (Axis == 1) { sx = S0; sy = N; sz = S1; }
					else { sx = S0; sy = S1; sz = N; }
					bBlocked = ((Mask >> static_cast<uint32_t>(sx + 4 * sy + 16 * sz)) & 1ull) != 0ull;
				}
				if (bBlocked)
				{
					Out = static_cast<uint16_t>(Out | (1u << static_cast<uint32_t>(S0 + 4 * S1)));
				}
			}
		}
		return Out;
	}

	inline uint16_t ConstructionFaceOpenFromProj(uint16_t ProjA, uint16_t ProjB)
	{
		return static_cast<uint16_t>(~(static_cast<uint32_t>(ProjA) | static_cast<uint32_t>(ProjB)) & 0xFFFFu);
	}

	inline int32_t PopCount16(uint16_t V)
	{
		int32_t N = 0;
		for (int32_t I = 0; I < 16; ++I)
		{
			N += (static_cast<uint32_t>(V) >> static_cast<uint32_t>(I)) & 1u;
		}
		return N;
	}

	/** True when the open 4x4 face mask contains a fully open 2x2 sub-square block (>= 0.5 m x 0.5 m opening). */
	inline bool FaceHasHalfMeterOpening(uint16_t OpenMask)
	{
		for (int32_t B0 = 0; B0 < 3; ++B0)
		{
			for (int32_t B1 = 0; B1 < 3; ++B1)
			{
				const uint32_t Quad = (1u << static_cast<uint32_t>(B0 + 4 * B1))
					| (1u << static_cast<uint32_t>(B0 + 1 + 4 * B1))
					| (1u << static_cast<uint32_t>(B0 + 4 * (B1 + 1)))
					| (1u << static_cast<uint32_t>(B0 + 1 + 4 * (B1 + 1)));
				if ((static_cast<uint32_t>(OpenMask) & Quad) == Quad)
				{
					return true;
				}
			}
		}
		return false;
	}

	/** Face permeability 0..1 between two cell projections (0 = sealed by construction, else open/16). */
	inline double ConstructionFaceFactorFromProj(uint16_t ProjA, uint16_t ProjB)
	{
		const uint16_t Open = ConstructionFaceOpenFromProj(ProjA, ProjB);
		if (!FaceHasHalfMeterOpening(Open))
		{
			return 0.0;
		}
		return static_cast<double>(PopCount16(Open)) / 16.0;
	}

	/** Face permeability 0..1 between two full cell masks along Axis (X=0, Y=1, Z=2). */
	inline double ConstructionFaceFactor(uint64_t MaskA, uint64_t MaskB, int32_t Axis)
	{
		if ((MaskA | MaskB) == 0ull)
		{
			return 1.0;
		}
		return ConstructionFaceFactorFromProj(ProjectConstructionFace(MaskA, Axis), ProjectConstructionFace(MaskB, Axis));
	}

	inline int32_t CountOccupiedSubVoxels(uint64_t Mask)
	{
		int32_t N = 0;
		for (uint64_t M = Mask; M != 0ull; M &= (M - 1ull))
		{
			++N;
		}
		return N;
	}

	/** A cell is construction-solid when at least half (>= 32 of 64) of its 25 cm sub-voxels are occupied. */
	inline bool IsConstructionSolidMask(uint64_t Mask)
	{
		return Mask != 0ull && CountOccupiedSubVoxels(Mask) >= 32;
	}

	/**
	 * Pure sub-voxel stamping helper: marks the 25 cm sub-voxels of water cell (CellX, CellY, CellZ)
	 * whose centre lies inside the world-space box [Min, Max] (a construction block AABB).
	 * Centres are 12.5 cm from the cell min corner and 25 cm apart, so any block at least 25 cm thick
	 * marks a contiguous set of sub-voxel layers (a 25 cm wall marks exactly one layer, regardless of
	 * how it is offset from the water lattice). Additive: ORs into Mask and returns it.
	 */
	inline uint64_t AddBoxToConstructionMask(int32_t CellX, int32_t CellY, int32_t CellZ,
		double MinX, double MinY, double MinZ, double MaxX, double MaxY, double MaxZ, uint64_t Mask = 0ull)
	{
		const double OX = static_cast<double>(CellX) * 100.0;
		const double OY = static_cast<double>(CellY) * 100.0;
		const double OZ = static_cast<double>(CellZ) * 100.0;
		const double Eps = 0.5; // cm tolerance for flush boundaries
		if (MaxX < OX + 12.5 - Eps || MinX > OX + 87.5 + Eps || MaxY < OY + 12.5 - Eps || MinY > OY + 87.5 + Eps || MaxZ < OZ + 12.5 - Eps || MinZ > OZ + 87.5 + Eps)
		{
			return Mask;
		}
		for (int32_t sz = 0; sz < 4; ++sz)
		{
			const double CZ = OZ + sz * 25.0 + 12.5;
			if (CZ < MinZ - Eps || CZ > MaxZ + Eps)
			{
				continue;
			}
			for (int32_t sy = 0; sy < 4; ++sy)
			{
				const double CY = OY + sy * 25.0 + 12.5;
				if (CY < MinY - Eps || CY > MaxY + Eps)
				{
					continue;
				}
				for (int32_t sx = 0; sx < 4; ++sx)
				{
					const double CX = OX + sx * 25.0 + 12.5;
					if (CX < MinX - Eps || CX > MaxX + Eps)
					{
						continue;
					}
					Mask |= (1ull << static_cast<uint32_t>(sx + 4 * sy + 16 * sz));
				}
			}
		}
		return Mask;
	}

	// ------------------------------------------------------------------ host interface
	// Terrain + baseline hydrology for one cell as seen by the simulation.
	struct FCellTerrain
	{
		bool bLoaded = false;          // false: chunk not loaded -> treated as solid ("provisional")
		bool bSolid = true;
		double BaselineVolCm3 = 0.0;   // baseline hydrology fill * 1e6 (0 outside water bodies)
		uint8_t BodyType = 0;          // EExoWaterBody
		uint16_t RegionId = 0;
	};

	class IWaterHost
	{
	public:
		virtual ~IWaterHost() {}
		/** Chunk load state + solidity + baseline hydrology for one cell. */
		virtual FCellTerrain QueryTerrain(int32_t X, int32_t Y, int32_t Z) const = 0;
		/** Baseline hydrology volume only (boundary reservoirs); no chunk lookups. */
		virtual double QueryBaselineVolCm3(int32_t X, int32_t Y, int32_t Z) const = 0;
		/**
		 * Vertical range of a 32 m column whose centre is at (CentreXCm, CentreYCm), world Z in cm.
		 * Must include the full baseline water body (surface and bed) of every cell in the column;
		 * see ComputeColumnRange().
		 */
		virtual FColumnRange QueryColumnRange(double CentreXCm, double CentreYCm) const = 0;
		/**
		 * Stage 5.2: terrain ground elevation (cm) at the centre of cell column (X, Y). Used as the
		 * bank crest basis for the lateral bank-confinement rule: a channel cell may only spill into
		 * this column when its water surface exceeds QueryGroundHeightCm(X, Y) + BankFreeboardCm +
		 * BankOverflowHeadCm. Called lazily only for non-channel neighbours of channel cells.
		 */
		virtual double QueryGroundHeightCm(int32_t X, int32_t Y) const { (void)X; (void)Y; return 0.0; }
		/**
		 * Stage 5.2: true when the out-of-grid cell (X,Y,Z) is a baseline flow cell whose river source
		 * is suppressed (baseline volume 0). A suppressed river reach that reaches the active-region
		 * border may then drain out of the simulated region instead of hitting a wall, so suppressing
		 * a baseline source really dries the reach out. Default false (land walls).
		 */
		virtual bool IsSuppressedFlowCell(int32_t X, int32_t Y, int32_t Z) const { (void)X; (void)Y; (void)Z; return false; }
		/**
		 * Stage 5.2: true when the cell column is a flowing baseline water column whose dominant river
		 * source is suppressed. RefreshBaselines drains every live cell of such a column (including
		 * over-baseline films above the normal water surface) to 0 volume.
		 */
		virtual bool IsCellBaselineSuppressed(int32_t X, int32_t Y, int32_t Z) const { (void)X; (void)Y; (void)Z; return false; }
		/**
		 * Stage 5.3: construction occupancy of the 1 m water cell (X,Y,Z) as a 64-bit mask of 4x4x4
		 * 25 cm sub-voxels (bit = sx + 4*sy + 16*sz). Construction blocks with Progress > 0 are
		 * solid. Default 0 = no construction (hosts without a construction subsystem).
		 */
		virtual uint64_t QueryConstructionMask(int32_t X, int32_t Y, int32_t Z) const { (void)X; (void)Y; (void)Z; return 0ull; }
	};

	/** Stage 5.2: one active river source injected into the simulation each fixed step. */
	struct FSource
	{
		int32_t X = 0;
		int32_t Y = 0;
		int32_t Z = 0;                      // injection layer (baseline surface cell)
		double PowerM3s = 0.0;              // nominal discharge (m^3/s)
		double MaxHeadCm = 0.0;             // hard surface cap at the source column (bank crest + overflow + margin)
		double BaseSurfaceZcm = 0.0;        // normal baseline surface at the source (inlet head base)
		int32_t SourceId = 0;
		bool bBaseline = false;
		// runtime state (lives in FSimulation::Sources only)
		int32_t StagnantSteps = 0;          // consecutive steps at the normal cap with zero injection
		bool bBoosting = false;             // backwater detected: full pressure up to MaxHeadCm
		// Stage 5.9 performance: cached owning column index + column coords for InjectSources (-1 = unresolved).
		int32_t CachedCol = -1;
		int32_t CachedCX = 0;
		int32_t CachedCY = 0;
	};

	// ------------------------------------------------------------------ ledger
	struct FLedger
	{
		double InitialVolumeCm3 = 0.0;
		double InflowCm3 = 0.0;
		double OutflowCm3 = 0.0;
		double BoundaryInflowCm3 = 0.0;
		double BoundaryOutflowCm3 = 0.0;
		double DebugInjectedCm3 = 0.0;
		double DebugRemovedCm3 = 0.0;
		double SourceInflowCm3 = 0.0;   // Stage 5.2 river source inflow (also counted in InflowCm3)
		double CurrentVolumeCm3 = 0.0;
		double GetError() const { return InitialVolumeCm3 + InflowCm3 - OutflowCm3 - CurrentVolumeCm3; }
	};

	// ------------------------------------------------------------------ cell / column
	enum : uint16_t
	{
		CF_Solid = 1u << 0,        // terrain solid (or unloaded chunk)
		CF_Barrier = 1u << 1,      // barrier/dam cell: blocks flow, holds no water
		CF_Provisional = 1u << 2,  // solid only because the chunk was not loaded
		CF_Waterfall = 1u << 3,    // committed waterfall flag (renderer)
		CF_WaterfallNext = 1u << 4,// scratch flag computed during the step
		CF_Fluent = 1u << 5,       // member of the fluent working set
		CF_DeltaStored = 1u << 6,  // DeltaVolumes currently holds an entry for this cell
		CF_Changed = 1u << 7,      // volume changed this step (scratch)
		CF_Channel = 1u << 8,      // Stage 5.2: baseline river/stream/waterfall footprint cell (bank-confined donor)
		CF_ConSolid = 1u << 9,     // Stage 5.3: construction-solid cell (>= 32/64 sub-voxels occupied): wall, holds no water
		CF_EventPending = 1u << 10,// Stage 5.9: cell key is queued in PendingEventCells (dedup without a hash set)
		CF_Rapids = 1u << 11,      // Stage 5.9: derived rapids state (Aeration >= RapidsAerationThreshold; exported, not persisted)
		// Stage 6.0 WATER-FX: cell was just reopened by a moving construction / floating structure (was CF_ConSolid).
		// While it refills, do NOT classify the inflow as a waterfall / plunge (no CF_Waterfall, aeration or impact
		// spike): otherwise every moving raft / vehicle in a lake spawned false waterfall faces + mist plumes around
		// itself. Cleared when the cell fills, becomes solid again or its column settles (SleepColumn).
		CF_ConRefill = 1u << 12
	};

	// One active cell. Only Volume is double (mass conservation); the rest is single precision.
	struct FCell
	{
		FCellKey Key;
		double Volume = 0.0;            // cm^3, 0..1e6
		float BaseVol = 0.0f;           // baseline hydrology volume (cm^3)
		float SyncedDeltaVol = 0.0f;    // last volume written to DeltaVolumes
		float StepStartVol = 0.0f;      // volume at the start of the current step (render dirtiness)
		float AbsFlux = 0.0f;           // sum of |dv| touching the cell this step
		float Aeration = 0.0f;          // Stage 5.9: committed foam / aeration / turbulence 0..1 (derived, not persisted)
		float ImpactSpeed = 0.0f;       // Stage 5.9: committed waterfall / plunge impact speed cm/s (derived)
		float AerationNext = 0.0f;      // Stage 5.9 scratch: plunge aeration requested this step
		float ImpactNext = 0.0f;        // Stage 5.9 scratch: impact speed requested this step
		float OutFlux[3] = { 0.0f, 0.0f, 0.0f }; // signed outgoing volume this step (+X,+Y,+Z)
		float Vel[3] = { 0.0f, 0.0f, 0.0f };     // smoothed velocity (cm/s)
		float BoundBase[6] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f }; // cached baseline vol of neighbour in dir d
		float BankCrestCm = -1.0e9f;              // Stage 5.2: lazy cache of ground(X,Y) + BankFreeboardCm
		uint64_t ConMask = 0ull;                  // Stage 5.3: 4x4x4 construction sub-voxel occupancy (0 = none)
		uint16_t ConProj[3] = { 0, 0, 0 };        // cached face projections of ConMask along X, Y, Z (16-bit each)
		uint16_t BoundConProj[6] = { 0, 0, 0, 0, 0, 0 }; // cached construction projection of an out-of-grid neighbour per dir
		uint8_t BoundConValid = 0;                // bit d set = BoundConProj[d] valid (cleared on construction changes)
		int32_t Column = -1;
		uint16_t Flags = 0;
		uint8_t BodyType = 0;
		uint16_t RegionId = 0;
		uint8_t bAlive = 0;
	};

	struct FColumn
	{
		int32_t CX = 0;
		int32_t CY = 0;
		int32_t ZMin = 0;
		int32_t ZMax = -1;
		int32_t Layers = 0;
		// 1024 * Layers entries: cell index >= 0, -1 = empty/unloaded, -2 = chunk unloaded
		std::vector<int32_t> Grid;
		bool bValid = false;
		bool bSleeping = false;
		bool bHasAwakeNeighbour = false; // scratch: some 4-neighbour XY column is awake this step
		int32_t QuietSteps = 0;
		double StepChange = 0.0;
		// Stage 5.9 performance: cached 4-neighbour column indices in dir order +X,-X,+Y,-Y (-1 = none/outside).
		int32_t NbrCol[4] = { -1, -1, -1, -1 };
		// Stage 5.9 performance: highest liquid layer seen in the last awake step (-1 = unknown, fall back to a full scan).
		int32_t TopWaterLayer = -1;
	};

	// Column water query result.
	struct FColumnWater
	{
		bool bActiveColumn = false;
		bool bHasWater = false;
		double SurfaceZ = 0.0;   // free surface elevation (cm)
		double BedZ = 0.0;       // bottom of the lowest contiguous water cell (cm)
		int32_t SurfaceCell = -1;
		int32_t BottomCell = -1;
		int32_t ColIdx = -1;
	};

	struct FFluentEntry
	{
		FCellKey Key;
		int32_t Cell = -1;
	};

	// ========================================================================
	// FSimulation
	// ========================================================================
	class FSimulation
	{
	public:
		// ---------------- public state (read by the Unreal adapter) ----------------
		const IWaterHost* Host = nullptr;
		FTuning Tuning;
		FLedger Ledger;

		int32_t VerticalAboveCm = 200;
		int32_t VerticalBelowCm = 800;

		std::vector<FCell> Cells;
		std::vector<int32_t> FreeCells;
		std::vector<FColumn> Columns;
		std::vector<int32_t> FreeColumns;
		std::unordered_map<FCellKey, int32_t, FCellKeyHash> ColumnMap;
		std::vector<FCellKey> PendingColumns;

		std::vector<FFluentEntry> Fluent;
		std::unordered_set<FCellKey, FCellKeyHash> FluentSet;
		std::vector<FCellKey> PendingFluent;

		// Stage 5.2: active river sources (replaced by the adapter/host runtime).
		std::vector<FSource> Sources;
		uint64_t SourceInflowEvents = 0;
		uint64_t RefreshSerial = 0;
		std::vector<FCellKey> LastRefreshDrained;   // diagnostics: cells drained by the latest RefreshBaselines
		std::vector<FCellKey> LastRefreshRefilled;  // diagnostics: cells refilled by the latest RefreshBaselines

		// Persistent-style state for the adapter.
		std::unordered_map<FCellKey, double, FCellKeyHash> DeltaVolumes;      // abs volume overrides vs baseline
		std::unordered_map<FCellKey, uint8_t, FCellKeyHash> Barriers;         // barrier kind per cell
		std::unordered_set<FChunkKey, FCellKeyHash> DirtyRenderChunks;        // 32 m chunk coords (3D)
		std::unordered_set<FChunkKey, FCellKeyHash> DirtyDeltaChunks;         // chunks whose saved delta changed
		// Stage 5.9: event queue as a vector + per-cell CF_EventPending flag (was an unordered_set insert per changed cell).
		// Keys are unique while queued; order of insertion is kept (the adapter sorts before flushing).
		std::vector<FCellKey> PendingEventCells;

		uint64_t StepCount = 0;
		uint64_t MutationCounter = 0;
		// Stage 5.9: bumped by every mutator except Step() (adapter stats cache invalidates immediately on edits,
		// while Tick-driven stepping refreshes the O(cells) counters at most a few times per second).
		uint64_t StatsEpoch = 0;

		/** Stage 5.9: drops every queued event key and its CF_EventPending flag. */
		void ClearPendingEvents()
		{
			for (const FCellKey& K : PendingEventCells)
			{
				const int32_t ci = FindActiveCell(K.X, K.Y, K.Z);
				if (ci >= 0 && Cells[ci].Key == K)
				{
					Cells[ci].Flags &= static_cast<uint16_t>(~CF_EventPending);
				}
			}
			PendingEventCells.clear();
		}
		void MarkStatsDirty() { ++StatsEpoch; }
		/** Stage 5.9: clears the render / delta dirty chunk queues and the cached last-chunk keys. */
		void ClearDirtyRenderChunks() { DirtyRenderChunks.clear(); bLastRenderChunkValid = false; }
		void ClearDirtyDeltaChunks() { DirtyDeltaChunks.clear(); bLastDeltaChunkValid = false; }

		// ---------------- lifecycle ----------------
		void Reset()
		{
			Cells.clear(); FreeCells.clear();
			Columns.clear(); FreeColumns.clear();
			ColumnMap.clear(); PendingColumns.clear();
			Fluent.clear(); FluentSet.clear(); PendingFluent.clear();
			Sources.clear(); SourceInflowEvents = 0;
			LastRefreshDrained.clear(); LastRefreshRefilled.clear();
			ConstructionChangeSerial = 0;
			DeltaVolumes.clear(); Barriers.clear();
			DirtyRenderChunks.clear(); DirtyDeltaChunks.clear(); PendingEventCells.clear();
			Ledger = FLedger();
			StepCount = 0;
			MutationCounter = 0;
			StatsEpoch = 0;
			bLastRenderChunkValid = false;
			bLastDeltaChunkValid = false;
			ScratchFluent.clear();
			ScratchFluent.shrink_to_fit();
		}

		void SetVerticalRange(int32_t InAboveCm, int32_t InBelowCm)
		{
			VerticalAboveCm = std::max(-3200, InAboveCm);
			VerticalBelowCm = std::max(0, InBelowCm);
		}

		/** Stage 5.2: replaces the active river source list (sources outside active columns are ignored per step). */
		void SetSources(const std::vector<FSource>& InSources)
		{
			Sources = InSources;
		}

		/**
		 * Stage 5.2: the host baseline changed without a terrain edit (e.g. a baseline river source was
		 * suppressed / restored). Clears the cached boundary baseline reservoirs and re-reads the
		 * baseline volume/body of every live cell; existing water volumes are kept (suppressed rivers
		 * drain naturally, restored rivers refill from their source / upstream boundary reservoir).
		 */
		void RefreshBaselines();

		/** Bank crest (ground + BankFreeboardCm) of the cell's column, cached lazily. */
		double GetBankCrestCm(int32_t Idx);

		/**
		 * Stage 5.3: construction blocks changed inside the inclusive 1 m cell box [MinCell, MaxCell]
		 * (the host has already updated the masks returned by QueryConstructionMask). Re-queries the
		 * construction mask of every live cell in the box (ring included), updates solidity
		 * (CF_ConSolid: newly solid cells lose their water like a barrier edit, removed blocks reopen
		 * the cell), invalidates face caches of the box and its 6-neighbourhood and wakes the affected
		 * columns. Cheap for single-block edits (box = a few cells).
		 */
		void OnConstructionChanged(int32_t MinX, int32_t MinY, int32_t MinZ, int32_t MaxX, int32_t MaxY, int32_t MaxZ);
		int32_t CountConstructionSolidCells() const;

		// ---------------- region management ----------------
		int32_t GetPendingColumnCount() const { return static_cast<int32_t>(PendingColumns.size()); }
		int32_t GetActiveColumnCount() const { return static_cast<int32_t>(ColumnMap.size()); }

		/**
		 * Recomputes the desired active chunk columns around (FocusChunkX, FocusChunkY):
		 * columns outside the radius are deactivated immediately (deltas are preserved),
		 * missing columns are appended to PendingColumns (activated by FlushPendingActivations).
		 */
		void UpdateActiveRegions(int32_t FocusChunkX, int32_t FocusChunkY, int32_t RadiusChunks)
		{
			RadiusChunks = std::clamp(RadiusChunks, 0, 6);
			std::vector<int32_t> ToDeactivate;
			for (const auto& KV : ColumnMap)
			{
				if (std::abs(KV.first.X - FocusChunkX) > RadiusChunks || std::abs(KV.first.Y - FocusChunkY) > RadiusChunks)
				{
					ToDeactivate.push_back(KV.second);
				}
			}
			std::sort(ToDeactivate.begin(), ToDeactivate.end());
			for (int32_t ColIdx : ToDeactivate)
			{
				DeactivateColumn(ColIdx);
			}
			PendingColumns.erase(std::remove_if(PendingColumns.begin(), PendingColumns.end(), [&](const FCellKey& K)
			{
				return std::abs(K.X - FocusChunkX) > RadiusChunks || std::abs(K.Y - FocusChunkY) > RadiusChunks;
			}), PendingColumns.end());
			// Deterministic activation order: Y outer, X inner.
			for (int32_t DY = -RadiusChunks; DY <= RadiusChunks; ++DY)
			{
				for (int32_t DX = -RadiusChunks; DX <= RadiusChunks; ++DX)
				{
					const FCellKey KC{ FocusChunkX + DX, FocusChunkY + DY, 0 };
					if (ColumnMap.find(KC) != ColumnMap.end()) continue;
					bool bPending = false;
					for (const FCellKey& P : PendingColumns) { if (P.X == KC.X && P.Y == KC.Y) { bPending = true; break; } }
					if (!bPending) PendingColumns.push_back(KC);
				}
			}
			++MutationCounter; ++StatsEpoch;
		}

		void FlushPendingActivations(int32_t MaxColumns)
		{
			int32_t Done = 0;
			while (!PendingColumns.empty() && Done < MaxColumns)
			{
				const FCellKey KC = PendingColumns.front();
				PendingColumns.erase(PendingColumns.begin());
				ActivateColumn(KC.X, KC.Y);
				++Done;
			}
		}

		void FlushAllPendingActivations() { FlushPendingActivations(std::numeric_limits<int32_t>::max()); }

		/** Wakes every column (e.g. after SetGravityEnabled(true)); resets quiet counters. */
		void WakeAllColumns()
		{
			for (int32_t i = 0; i < static_cast<int32_t>(Columns.size()); ++i)
			{
				if (!Columns[i].bValid) continue;
				WakeColumn(i);
				Columns[i].QuietSteps = 0;
				Columns[i].StepChange = 0.0;
			}
			++MutationCounter; ++StatsEpoch;
		}

		void DeactivateAllColumns()
		{
			std::vector<int32_t> All;
			All.reserve(ColumnMap.size());
			for (const auto& KV : ColumnMap) All.push_back(KV.second);
			std::sort(All.begin(), All.end());
			for (int32_t ColIdx : All) DeactivateColumn(ColIdx);
			PendingColumns.clear();
			++MutationCounter; ++StatsEpoch;
		}

		/** True when nothing can move without an external wake (all materialised columns asleep, no pending fluent cells). */
		bool IsIdle() const
		{
			if (!PendingFluent.empty()) return false;
			for (const FColumn& Col : Columns)
			{
				if (Col.bValid && !Col.bSleeping) return false;
			}
			// Stage 5.2: an active river source whose column is below its hard head cap keeps the
			// simulation alive (it will inject on the next step); a source backed up to its cap
			// (e.g. behind a closed dam) lets the world sleep until something changes.
			for (const FSource& S : Sources)
			{
				if (!(S.PowerM3s > 0.0)) continue;
				const auto It = ColumnMap.find(FCellKey{ FloorDiv32(S.X), FloorDiv32(S.Y), 0 });
				if (It == ColumnMap.end()) continue;
				const FColumnWater CW = GetColumnWater(S.X, S.Y);
				if (!CW.bHasWater || CW.SurfaceZ < S.MaxHeadCm - 0.05) return false;
			}
			return true;
		}

		/** Total number of materialised cells (diagnostics / stats caching). */
		int32_t NumAliveCells() const
		{
			int32_t N = 0;
			for (const FCell& C : Cells) if (C.bAlive) ++N;
			return N;
		}

		// ---------------- lookups ----------------
		const FCell* FindCellPtr(int32_t X, int32_t Y, int32_t Z) const
		{
			const int32_t Idx = FindActiveCell(X, Y, Z);
			return Idx >= 0 ? &Cells[Idx] : nullptr;
		}

		int32_t FindActiveCell(int32_t X, int32_t Y, int32_t Z) const
		{
			const auto It = ColumnMap.find(FCellKey{ FloorDiv32(X), FloorDiv32(Y), 0 });
			if (It == ColumnMap.end()) return -1;
			const FColumn& Col = Columns[It->second];
			const int32_t Layer = Z - Col.ZMin;
			if (Layer < 0 || Layer >= Col.Layers) return -1;
			const int32_t Lx = X - Col.CX * ChunkCells;
			const int32_t Ly = Y - Col.CY * ChunkCells;
			const int32_t Slot = Col.Grid[(static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers + Layer];
			return Slot >= 0 ? Slot : -1;
		}

		const FColumn* FindColumn(int32_t ChunkX, int32_t ChunkY) const
		{
			const auto It = ColumnMap.find(FCellKey{ ChunkX, ChunkY, 0 });
			return It == ColumnMap.end() ? nullptr : &Columns[It->second];
		}

		static double EffectiveBase(const FCell& C)
		{
			return (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) ? 0.0 : static_cast<double>(C.BaseVol);
		}

		/** Free-surface elevation (cm) of a column cell: cell bottom + volume / 10000. */
		static double HeadOf(const FCell& C)
		{
			return CellBottomZ(C.Key.Z) + C.Volume / CellAreaCm2;
		}

		// ---------------- column water query ----------------
		FColumnWater GetColumnWater(int32_t X, int32_t Y) const
		{
			FColumnWater R;
			const auto It = ColumnMap.find(FCellKey{ FloorDiv32(X), FloorDiv32(Y), 0 });
			if (It == ColumnMap.end()) return R;
			const FColumn& Col = Columns[It->second];
			R.bActiveColumn = true;
			R.ColIdx = It->second;
			const int32_t Lx = X - Col.CX * ChunkCells;
			const int32_t Ly = Y - Col.CY * ChunkCells;
			const size_t Base = (static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers;
			int32_t Layer = Col.Layers - 1;
			for (; Layer >= 0; --Layer)
			{
				const int32_t ci = Col.Grid[Base + Layer];
				if (ci < 0) continue;
				const FCell& C = Cells[ci];
				if ((C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) == 0 && C.Volume > 0.0) break;
			}
			if (Layer < 0) return R;
			const int32_t TopIdx = Col.Grid[Base + Layer];
			const FCell& Top = Cells[TopIdx];
			R.bHasWater = true;
			R.SurfaceCell = TopIdx;
			R.SurfaceZ = HeadOf(Top);
			int32_t BotLayer = Layer;
			while (BotLayer - 1 >= 0)
			{
				const int32_t ci = Col.Grid[Base + BotLayer - 1];
				if (ci < 0) break;
				const FCell& C = Cells[ci];
				if ((C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) || C.Volume <= 0.0) break;
				--BotLayer;
			}
			const int32_t BotIdx = Col.Grid[Base + BotLayer];
			R.BottomCell = BotIdx;
			R.BedZ = CellBottomZ(Cells[BotIdx].Key.Z);
			if (R.BedZ > R.SurfaceZ) R.BedZ = R.SurfaceZ;
			return R;
		}

		// ---------------- simulation step ----------------
		void Step();

		// ---------------- edits ----------------
		double InjectWater(double Cx, double Cy, double Cz, double RadiusCm, double AmountCm3);
		double DrainWater(double Cx, double Cy, double Cz, double RadiusCm);
		int32_t AddBarriers(double Cx, double Cy, double Cz, double RadiusCm, uint8_t Kind, std::vector<FCellKey>& OutChanged);
		int32_t RemoveBarriers(double Cx, double Cy, double Cz, double RadiusCm, std::vector<FCellKey>& OutChanged);
		bool SetBarrierCell(const FCellKey& K, uint8_t Kind);
		bool ClearBarrierCell(const FCellKey& K);

		// ---------------- terrain coupling ----------------
		void OnChunkReady(int32_t ChunkX, int32_t ChunkY, int32_t ChunkZ);
		void ReevaluateCellKey(const FCellKey& K);
		void TouchCellKey(const FCellKey& K);

		// ---------------- deltas / persistence helpers ----------------
		/**
		 * Absolute volume override for a cell (persisted delta / confirmed WaterCellsDelta).
		 * Updates DeltaVolumes immediately; updates the live cell when active.
		 * Returns true when the stored state changed.
		 */
		bool ApplyDeltaCell(const FCellKey& K, double Vol, bool bMarkDeltaDirty);
		/** Resets every cell of a 32 m chunk (any Z) to baseline (server-side / client resync). */
		void ResetChunkToBaseline(const FChunkKey& Chunk);
		/** Exact delta sync for a live cell (used at sleep, deactivation, edits). */
		void SyncDeltaExact(int32_t Idx);
		/** Counts active/water/waterfall cells and columns (O(cells)). */
		void ComputeCounts(int32_t& OutActiveCells, int32_t& OutWaterCells, int32_t& OutWaterfalls, int32_t& OutSleepingColumns, int32_t& OutActiveColumns) const;

	private:
		// ---------------- cell pool ----------------
		int32_t AllocCell()
		{
			int32_t Idx;
			if (!FreeCells.empty())
			{
				Idx = FreeCells.back();
				FreeCells.pop_back();
				Cells[Idx] = FCell();
			}
			else
			{
				Idx = static_cast<int32_t>(Cells.size());
				Cells.emplace_back();
			}
			Cells[Idx].bAlive = 1;
			return Idx;
		}

		// ---------------- column activation ----------------
		void ActivateColumn(int32_t CX, int32_t CY);
		void DeactivateColumn(int32_t ColIdx);
		void InitCellFresh(int32_t Idx);
		void ReevaluateCell(int32_t Idx);

		// ---------------- neighbour access ----------------
		/** Finds a cell by absolute cell coords relative to OwnerCol (dense path when inside the same column). */
		int32_t FindNeighbourCell(int32_t OwnerColIdx, int32_t X, int32_t Y, int32_t Z) const
		{
			const FColumn& ColA = Columns[OwnerColIdx];
			const int32_t Lx = X - ColA.CX * ChunkCells;
			const int32_t Ly = Y - ColA.CY * ChunkCells;
			if (static_cast<uint32_t>(Lx) < static_cast<uint32_t>(ChunkCells) && static_cast<uint32_t>(Ly) < static_cast<uint32_t>(ChunkCells))
			{
				const int32_t Layer = Z - ColA.ZMin;
				if (static_cast<uint32_t>(Layer) < static_cast<uint32_t>(ColA.Layers))
				{
					const int32_t Slot = ColA.Grid[(static_cast<size_t>(Ly) * ChunkCells + Lx) * ColA.Layers + Layer];
					return Slot >= 0 ? Slot : -1;
				}
				return -1;
			}
			const int32_t CX = FloorDiv32(X);
			const int32_t CY = FloorDiv32(Y);
			const auto It = ColumnMap.find(FCellKey{ CX, CY, 0 });
			if (It == ColumnMap.end()) return -1;
			const FColumn& ColB = Columns[It->second];
			const int32_t LayerB = Z - ColB.ZMin;
			if (static_cast<uint32_t>(LayerB) >= static_cast<uint32_t>(ColB.Layers)) return -1;
			const int32_t BX = X - ColB.CX * ChunkCells;
			const int32_t BY = Y - ColB.CY * ChunkCells;
			const int32_t Slot = ColB.Grid[(static_cast<size_t>(BY) * ChunkCells + BX) * ColB.Layers + LayerB];
			return Slot >= 0 ? Slot : -1;
		}

		// ---------------- fluent set ----------------
		bool IsValidEntry(const FFluentEntry& E) const
		{
			return E.Cell >= 0 && E.Cell < static_cast<int32_t>(Cells.size()) && Cells[E.Cell].bAlive != 0 && Cells[E.Cell].Key == E.Key;
		}

		void MarkFluentKey(const FCellKey& K, int32_t Idx)
		{
			FCell& C = Cells[Idx];
			if (C.Flags & CF_Fluent) return;
			C.Flags |= CF_Fluent;
			FluentSet.insert(K);
			PendingFluent.push_back(K);
		}

		void MarkFluent(int32_t Idx)
		{
			if (Idx < 0) return;
			if (Cells[Idx].Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) return;
			MarkFluentKey(Cells[Idx].Key, Idx);
		}

		/**
		 * A cell that contains water (or just received some). The cell itself joins the fluent set
		 * when it is partial (not completely full) or when bForceSelf is set; full cells that are
		 * only baseline deep water stay DORMANT (not fluent) until something drains or disturbs them.
		 * Every non-full air neighbour (empty or partial water) is marked frontier/fluent, which
		 * keeps the invariant "every non-full air neighbour of a water cell is fluent" (the edge
		 * sweep processes edges touching a non-fluent cell from the fluent side in any direction).
		 */
		void MarkWaterCell(int32_t Idx, bool bForceSelf)
		{
			if (Idx < 0) return;
			if (Cells[Idx].Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) return;
			const FCellKey K = Cells[Idx].Key;
			const int32_t ColIdx = Cells[Idx].Column;
			if (bForceSelf || Cells[Idx].Volume < CellVolumeCm3 - 0.5)
			{
				MarkFluentKey(K, Idx);
			}
			for (int32_t d = 0; d < 6; ++d)
			{
				// Stage 5.9: the dry air cell directly ABOVE a partial water cell can never receive water
				// (its head equals the donor's ceiling), so it is not added to the fluent frontier until water
				// reaches its own layer horizontally. Halves the fluent set of calm lakes (25 600 vs 51 200 for
				// 25 full chunk columns); water rising / falling still propagates via horizontal marking.
				const int32_t N = FindNeighbourCell(ColIdx, K.X + DirDX[d], K.Y + DirDY[d], K.Z + DirDZ[d]);
				if (N < 0) continue;
				const FCell& NC = Cells[N];
				if (NC.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
				if (DirDZ[d] > 0 && NC.Volume <= 0.0) continue;
				if (NC.Volume < CellVolumeCm3 - 0.5) MarkFluentKey(NC.Key, N);
			}
		}

		/** An air (water-free) cell that must be simulated: it and its empty air neighbours become frontier cells. */
		void MarkAirFluent(int32_t Idx)
		{
			if (Idx < 0) return;
			if (Cells[Idx].Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) return;
			const FCellKey K = Cells[Idx].Key;
			const int32_t ColIdx = Cells[Idx].Column;
			MarkFluentKey(K, Idx);
			for (int32_t d = 0; d < 6; ++d)
			{
				const int32_t N = FindNeighbourCell(ColIdx, K.X + DirDX[d], K.Y + DirDY[d], K.Z + DirDZ[d]);
				if (N < 0) continue;
				const FCell& NC = Cells[N];
				if (NC.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
				if (NC.Volume <= 0.0) MarkFluentKey(NC.Key, N);
			}
		}

		double GetNeighbourBaselineVolCached(int32_t Idx, int32_t Dir);
		bool HasWaterNeighbourOrReservoir(int32_t Idx);
		void ApplyPendingFluent();
		void PruneFluent();
		void WakeColumn(int32_t ColIdx);
		void SleepColumn(int32_t ColIdx);

		// ---------------- flux ----------------
		void ProcessEdge(int32_t AIdx, int32_t BIdx, int32_t Dir, double BetaH, double BetaV);
		void ProcessBoundary(int32_t AIdx, int32_t Dir, double BetaB);
		/** Stage 5.2: continuous river-source inflow for one step (before the edge sweep). */
		void InjectSources(double Dt, double BetaH);
		/** Stage 5.3: stores a cell's construction mask + face projections (returns true if it changed). */
		bool SetCellConMask(int32_t Idx, uint64_t NewMask);
		/** Stage 5.3: cached projection of the out-of-grid neighbour in direction Dir (axis 0=X,1=Y). */
		uint16_t GetOutsideConProj(int32_t Idx, int32_t Dir, int32_t Axis);
		uint64_t ConstructionChangeSerial = 0;

		// ---------------- bookkeeping ----------------
		// Stage 5.9: the sweep touches thousands of cells per step that mostly live in the same few 32 m chunks.
		// Remember the last inserted chunk key so repeated inserts collapse into a 3-int compare (no hash, no probe).
		FChunkKey LastRenderChunkKey;
		bool bLastRenderChunkValid = false;
		FChunkKey LastDeltaChunkKey;
		bool bLastDeltaChunkValid = false;
		std::vector<FFluentEntry> ScratchFluent;
		void MarkRenderChunk(const FCellKey& CellKey)
		{
			const FChunkKey CK = ChunkOf(CellKey);
			if (bLastRenderChunkValid && CK == LastRenderChunkKey) return;
			LastRenderChunkKey = CK;
			bLastRenderChunkValid = true;
			DirtyRenderChunks.insert(CK);
		}
		void MarkDeltaChunk(const FCellKey& CellKey)
		{
			const FChunkKey CK = ChunkOf(CellKey);
			if (bLastDeltaChunkValid && CK == LastDeltaChunkKey) return;
			LastDeltaChunkKey = CK;
			bLastDeltaChunkValid = true;
			DirtyDeltaChunks.insert(CK);
		}
		/** Stage 5.9: recomputes the cached 4-neighbour column index table (cheap: 25 active columns). */
		void RelinkColumnNeighbours();
		/** Stage 5.9: commits/decays aeration + impact speed and the rapids flag for one awake cell. */
		void UpdateFlowFields(int32_t Idx, double SpeedCmS, double MaxDrop, double Decay);
		void BookExternalVolume(FCell& C, double DeltaCm3);
		void AfterStepCellChanged(int32_t Idx);
		void TouchEventsFor(const FCell& C);
		void SetCellVolumeExternal(int32_t Idx, double NewVol);
		/** Sphere (cell centres within RadiusCm) -> active air cells; sorted by key. */
		void CollectAirCellsInSphere(double Cx, double Cy, double Cz, double RadiusCm, std::vector<int32_t>& Out) const;
		/** Sphere (cell centres within RadiusCm) -> all active cells (incl. solid); sorted by key. */
		void CollectAllCellsInSphere(double Cx, double Cy, double Cz, double RadiusCm, std::vector<int32_t>& Out) const;
	};

	// ========================================================================
	// Implementation
	// ========================================================================

	// ---------------------------------------------------------------- fluent set
	inline double FSimulation::GetNeighbourBaselineVolCached(int32_t Idx, int32_t Dir)
	{
		FCell& C = Cells[Idx];
		if (C.BoundBase[Dir] < 0.0f)
		{
			const double V = Host->QueryBaselineVolCm3(C.Key.X + DirDX[Dir], C.Key.Y + DirDY[Dir], C.Key.Z + DirDZ[Dir]);
			const double Clamped = std::clamp(V, 0.0, CellVolumeCm3);
			C.BoundBase[Dir] = static_cast<float>(std::min(Clamped, static_cast<double>(std::numeric_limits<float>::max())));
		}
		return static_cast<double>(C.BoundBase[Dir]);
	}

	inline bool FSimulation::HasWaterNeighbourOrReservoir(int32_t Idx)
	{
		const FCellKey K = Cells[Idx].Key;
		const int32_t ColIdx = Cells[Idx].Column;
		for (int32_t d = 0; d < 6; ++d)
		{
			// Stage 5.9: water directly BELOW an air cell can never fill it (its free surface is at or below
			// the air cell's bottom), so it does not make the cell a frontier cell. This keeps the dry air
			// layer above a calm lake surface out of the fluent working set.
			if (DirDZ[d] < 0) continue;
			const int32_t N = FindNeighbourCell(ColIdx, K.X + DirDX[d], K.Y + DirDY[d], K.Z + DirDZ[d]);
			if (N >= 0)
			{
				if (Cells[N].Volume > 0.0) return true;
			}
			else if (DirDZ[d] == 0)
			{
				// Out-of-grid vertical neighbours are walls (the water column is always materialised
				// down to its bed), so only horizontal reservoir neighbours make an empty cell frontier.
				if (GetNeighbourBaselineVolCached(Idx, d) > 0.0) return true;
			}
		}
		return false;
	}

	// Stage 5.9: incremental in-place merge (no per-step O(F) allocation / copy when no new cells joined).
	inline void FSimulation::ApplyPendingFluent()
	{
		if (PendingFluent.empty()) return;
		const size_t OldSize = Fluent.size();
		for (const FCellKey& K : PendingFluent)
		{
			const int32_t ci = FindActiveCell(K.X, K.Y, K.Z);
			if (ci >= 0 && (Cells[ci].Flags & CF_Fluent)) Fluent.push_back(FFluentEntry{ K, ci });
		}
		PendingFluent.clear();
		if (Fluent.size() == OldSize) return;
		std::sort(Fluent.begin() + static_cast<std::ptrdiff_t>(OldSize), Fluent.end(), [](const FFluentEntry& A, const FFluentEntry& B) { return A.Key < B.Key; });
		// Deduplicate the appended tail, then merge it into the already sorted prefix in place.
		Fluent.erase(std::unique(Fluent.begin() + static_cast<std::ptrdiff_t>(OldSize), Fluent.end(), [](const FFluentEntry& A, const FFluentEntry& B) { return A.Key == B.Key; }), Fluent.end());
		if (OldSize == 0) return;
		std::inplace_merge(Fluent.begin(), Fluent.begin() + static_cast<std::ptrdiff_t>(OldSize), Fluent.end(), [](const FFluentEntry& A, const FFluentEntry& B) { return A.Key < B.Key; });
		// A key that was in both the prefix and the appended tail is now adjacent: drop the later duplicate.
		if (Fluent.size() > 1)
		{
			size_t W = 1;
			for (size_t R = 1; R < Fluent.size(); ++R)
			{
				if (Fluent[R].Key != Fluent[W - 1].Key) Fluent[W++] = Fluent[R];
			}
			Fluent.resize(W);
		}
	}

	// Stage 5.9: in-place compaction (the old version allocated and copied the whole fluent vector every step).
	inline void FSimulation::PruneFluent()
	{
		if (Fluent.empty()) return;
		size_t W = 0;
		const size_t N = Fluent.size();
		for (size_t R = 0; R < N; ++R)
		{
			const FFluentEntry& E = Fluent[R];
			bool bKeep = false;
			if (IsValidEntry(E))
			{
				const FCell& C = Cells[E.Cell];
				if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) bKeep = false;
				else if (C.Volume > 0.0) bKeep = true;
				else bKeep = HasWaterNeighbourOrReservoir(E.Cell);
			}
			if (bKeep)
			{
				if (W != R) Fluent[W] = E;
				++W;
			}
			else
			{
				if (E.Cell >= 0 && E.Cell < static_cast<int32_t>(Cells.size()) && Cells[E.Cell].bAlive != 0 && Cells[E.Cell].Key == E.Key)
				{
					FCell& C = Cells[E.Cell];
					C.Flags &= static_cast<uint16_t>(~CF_Fluent);
					// Stage 5.9: a dry air cell dropping out of the frontier carries no current / aeration.
					// (Otherwise a drained cell kept a stale velocity forever when its column stayed awake.)
					if (C.Volume <= 0.0 && !(C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)))
					{
						C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
						C.Aeration = 0.0f;
						C.ImpactSpeed = 0.0f;
						C.Flags &= static_cast<uint16_t>(~(CF_Rapids | CF_Waterfall));
					}
				}
				FluentSet.erase(E.Key);
			}
		}
		if (W != N) Fluent.resize(W);
	}

	// ---------------------------------------------------------------- column lifecycle
	inline void FSimulation::InitCellFresh(int32_t Idx)
	{
		FCell& C = Cells[Idx];
		const FCellKey K = C.Key;
		const FCellTerrain T = Host->QueryTerrain(K.X, K.Y, K.Z);
		const bool bBarrier = Barriers.find(K) != Barriers.end();

		C.Volume = 0.0;
		C.BaseVol = static_cast<float>(std::clamp(T.BaselineVolCm3, 0.0, CellVolumeCm3));
		C.SyncedDeltaVol = 0.0f;
		C.StepStartVol = 0.0f;
		C.AbsFlux = 0.0f;
		C.OutFlux[0] = C.OutFlux[1] = C.OutFlux[2] = 0.0f;
		C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
		for (int32_t d = 0; d < 6; ++d)
		{
			C.BoundBase[d] = -1.0f;
			C.BoundConProj[d] = 0;
		}
		C.BoundConValid = 0;
		C.ConMask = 0ull;
		C.ConProj[0] = C.ConProj[1] = C.ConProj[2] = 0;
		C.Flags = 0;
		C.BodyType = 0;
		C.RegionId = 0;
		C.BankCrestCm = -1.0e9f;
		if (T.bSolid || !T.bLoaded)
		{
			C.Flags |= CF_Solid;
			if (!T.bLoaded) C.Flags |= CF_Provisional;
		}
		else
		{
			C.BodyType = T.BodyType;
			C.RegionId = T.RegionId;
			if (IsFlowBodyType(T.BodyType)) C.Flags |= CF_Channel;
			// Stage 5.3: construction occupancy of this 1 m cell (walls / buildings are watertight).
			const uint64_t ConMask = Host->QueryConstructionMask(K.X, K.Y, K.Z);
			C.ConMask = ConMask;
			C.ConProj[0] = ProjectConstructionFace(ConMask, 0);
			C.ConProj[1] = ProjectConstructionFace(ConMask, 1);
			C.ConProj[2] = ProjectConstructionFace(ConMask, 2);
			if (IsConstructionSolidMask(ConMask))
			{
				C.Flags |= CF_ConSolid;
			}
		}
		if (bBarrier) C.Flags |= CF_Barrier;

		if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid))
		{
			// Water cannot exist in solid / barrier / construction-solid cells: drop any stale
			// override. Exception: a PROVISIONAL solid cell (chunk not loaded yet) keeps its saved
			// override so that ReevaluateCell can restore the water when OnChunkReady delivers the
			// real terrain.
			if (!(C.Flags & CF_Provisional) || bBarrier)
			{
				const auto It = DeltaVolumes.find(K);
				if (It != DeltaVolumes.end())
				{
					DeltaVolumes.erase(It);
					MarkDeltaChunk(K);
				}
			}
			return;
		}

		double Vol = static_cast<double>(C.BaseVol);
		const auto It = DeltaVolumes.find(K);
		if (It != DeltaVolumes.end()) Vol = It->second;
		Vol = std::clamp(Vol, 0.0, CellVolumeCm3);
		C.Volume = Vol;
		C.StepStartVol = static_cast<float>(Vol);
		if (Vol > 0.0)
		{
			Ledger.CurrentVolumeCm3 += Vol;
			Ledger.InitialVolumeCm3 += Vol;
		}
		const double Dev = Vol - static_cast<double>(C.BaseVol);
		if (std::fabs(Dev) > Tuning.DeltaEpsilonCm3)
		{
			C.Flags |= CF_DeltaStored;
			C.SyncedDeltaVol = static_cast<float>(Vol);
			DeltaVolumes[K] = Vol;
		}
		else if (It != DeltaVolumes.end())
		{
			DeltaVolumes.erase(K);
			MarkDeltaChunk(K);
		}
	}

	inline void FSimulation::ReevaluateCell(int32_t Idx)
	{
		FCell& C = Cells[Idx];
		const FCellKey K = C.Key;
		const FCellTerrain T = Host->QueryTerrain(K.X, K.Y, K.Z);
		if (!T.bLoaded)
		{
			// No terrain information (chunk unloaded): keep the cached state untouched.
			return;
		}
		const bool bSolidNow = T.bSolid;
		const bool bWasSolid = (C.Flags & CF_Solid) != 0;
		const bool bWasProvisional = (C.Flags & CF_Provisional) != 0;
		const bool bBarrier = (C.Flags & CF_Barrier) != 0;
		C.Flags &= static_cast<uint16_t>(~CF_Provisional);

		if (bSolidNow && !bWasSolid)
		{
			// Terrain became solid (collapse / fill): water in the cell is displaced.
			if (C.Volume > 0.0)
			{
				Ledger.CurrentVolumeCm3 -= C.Volume;
				Ledger.OutflowCm3 += C.Volume;
				C.Volume = 0.0;
			}
			C.Flags |= CF_Solid;
			C.BoundConValid = 0;
			C.Flags &= static_cast<uint16_t>(~(CF_WaterfallNext));
			if (C.Flags & CF_Waterfall) { C.Flags &= static_cast<uint16_t>(~CF_Waterfall); MarkRenderChunk(K); }
			C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
			C.OutFlux[0] = C.OutFlux[1] = C.OutFlux[2] = 0.0f;
			C.AbsFlux = 0.0f;
			WakeColumn(C.Column);
			SyncDeltaExact(Idx);
			MarkRenderChunk(K);
		}
		else if (!bSolidNow && bWasSolid)
		{
			// Terrain became air:
			//  - a PROVISIONAL solid (chunk was not loaded when the column activated) is initialised
			//    exactly like a fresh activation: baseline hydrology water appears (unless a saved /
			//    delta override exists);
			//  - a real solid turned air by a dig starts dry and only receives water by flow.
			C.Flags &= static_cast<uint16_t>(~(CF_Solid | CF_Provisional | CF_Channel | CF_ConSolid));
			if (IsFlowBodyType(T.BodyType)) C.Flags |= CF_Channel;
			C.BoundConValid = 0;
			// Stage 5.3: pick up the construction occupancy of the cell (a provisional cell may have been
			// activated before its construction mask existed).
			{
				const uint64_t ConMask = Host->QueryConstructionMask(K.X, K.Y, K.Z);
				C.ConMask = ConMask;
				C.ConProj[0] = ProjectConstructionFace(ConMask, 0);
				C.ConProj[1] = ProjectConstructionFace(ConMask, 1);
				C.ConProj[2] = ProjectConstructionFace(ConMask, 2);
				if (IsConstructionSolidMask(ConMask))
				{
					C.Flags |= CF_ConSolid;
				}
			}
			const bool bConSolid = (C.Flags & CF_ConSolid) != 0;
			C.BaseVol = static_cast<float>(std::clamp(T.BaselineVolCm3, 0.0, CellVolumeCm3));
			C.BodyType = T.BodyType;
			C.RegionId = T.RegionId;
			C.BankCrestCm = -1.0e9f;
			C.Volume = 0.0;
			C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
			C.OutFlux[0] = C.OutFlux[1] = C.OutFlux[2] = 0.0f;
			C.AbsFlux = 0.0f;
			double InitVol = 0.0;
			const auto It = DeltaVolumes.find(K);
			if (It != DeltaVolumes.end() && !bBarrier && !bConSolid)
			{
				InitVol = std::clamp(It->second, 0.0, CellVolumeCm3);
			}
			else if (bWasProvisional && !bBarrier && !bConSolid)
			{
				InitVol = static_cast<double>(C.BaseVol);
			}
			if (!bBarrier && !bConSolid && InitVol > 0.0)
			{
				C.Volume = InitVol;
				Ledger.CurrentVolumeCm3 += InitVol;
				Ledger.InitialVolumeCm3 += InitVol;
			}
			C.StepStartVol = static_cast<float>(C.Volume);
			if (!bBarrier && !bConSolid)
			{
				WakeColumn(C.Column);
				// Partial water becomes fluent; full baseline water stays dormant (deep lake cells).
				if (C.Volume > 0.0) MarkWaterCell(Idx, false);
				else MarkAirFluent(Idx);
			}
			SyncDeltaExact(Idx); // keeps CF_DeltaStored / DeltaVolumes consistent (incl. "dug below baseline" -> 0 override)
			MarkRenderChunk(K);
		}
		else if (!bSolidNow)
		{
			// air -> air: refresh hydrology body classification (baseline is pure except for suppressed
			// river sources / hydrology changes, so usually only BaseVol moves).
			C.BodyType = T.BodyType;
			C.RegionId = T.RegionId;
			C.Flags &= static_cast<uint16_t>(~CF_Channel);
			if (IsFlowBodyType(T.BodyType)) C.Flags |= CF_Channel;
			if (C.BaseVol != static_cast<float>(std::clamp(T.BaselineVolCm3, 0.0, CellVolumeCm3)))
			{
				C.BaseVol = static_cast<float>(std::clamp(T.BaselineVolCm3, 0.0, CellVolumeCm3));
				SyncDeltaExact(Idx);
			}
		}
	}

	inline void FSimulation::ActivateColumn(int32_t CX, int32_t CY)
	{
		const FCellKey KC{ CX, CY, 0 };
		if (ColumnMap.find(KC) != ColumnMap.end()) return;

		int32_t ColIdx;
		if (!FreeColumns.empty())
		{
			ColIdx = FreeColumns.back();
			FreeColumns.pop_back();
		}
		else
		{
			ColIdx = static_cast<int32_t>(Columns.size());
			Columns.emplace_back();
		}
		{
			FColumn& Col = Columns[ColIdx];
			Col = FColumn();
			Col.CX = CX;
			Col.CY = CY;
			Col.bValid = true;
			const double CentreX = (static_cast<double>(CX) * ChunkCells + 16.0) * CellSizeCm;
			const double CentreY = (static_cast<double>(CY) * ChunkCells + 16.0) * CellSizeCm;
			// The host returns a range that always covers the full baseline water body of the column
			// (surface + margin above, bed + margin below) unioned with the terrain range; the
			// focus Z never influences it, so diving/swimming cannot truncate a deep lake.
			const FColumnRange Range = Host->QueryColumnRange(CentreX, CentreY);
			Col.ZMin = static_cast<int32_t>(std::floor(Range.BottomZcm / CellSizeCm));
			int32_t ZMax = static_cast<int32_t>(std::floor(Range.TopZcm / CellSizeCm));
			if (ZMax < Col.ZMin) ZMax = Col.ZMin;
			if (ZMax - Col.ZMin + 1 > MaxLayersPerColumn)
			{
				// Hard guard: keep the top of the range (surface + air) and raise the bottom.
				Col.ZMin = ZMax - MaxLayersPerColumn + 1;
			}
			Col.Layers = ZMax - Col.ZMin + 1;
			Col.ZMax = ZMax;
			Col.Grid.assign(static_cast<size_t>(ChunkCells * ChunkCells) * Col.Layers, -1);
			ColumnMap[KC] = ColIdx;
		}
		// Materialize cells.
		{
			FColumn& Col = Columns[ColIdx];
			for (int32_t Ly = 0; Ly < ChunkCells; ++Ly)
			{
				for (int32_t Lx = 0; Lx < ChunkCells; ++Lx)
				{
					for (int32_t L = 0; L < Col.Layers; ++L)
					{
						const int32_t ci = AllocCell();
						Cells[ci].Key = FCellKey{ CX * ChunkCells + Lx, CY * ChunkCells + Ly, Col.ZMin + L };
						Cells[ci].Column = ColIdx;
						Col.Grid[(static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers + L] = ci;
						InitCellFresh(ci);
					}
				}
			}
		}
		// Build the initial fluent/frontier set.
		//  - Partial water cells (the free surface) are fluent, as are all non-full air neighbours
		//    of any water cell (frontier). Deep full baseline cells stay DORMANT: they are excluded
		//    from the fluent working set (a 40 m lake column then costs O(surface) per step, not
		//    O(depth x 1024)). Edges touching a dormant cell are processed from the fluent side.
		//  - A dormant full cell on an XY border is made fluent when the out-of-range baseline
		//    neighbour at the same Z is a partial surface cell with a different head (a waterfall
		//    step / lower water body outside the active region), so it can spill/drain across the
		//    border.
		{
			const FColumn& Col = Columns[ColIdx];
			for (int32_t Ly = 0; Ly < ChunkCells; ++Ly)
			{
				for (int32_t Lx = 0; Lx < ChunkCells; ++Lx)
				{
					const bool bBorderXY = (Lx == 0 || Lx == ChunkCells - 1 || Ly == 0 || Ly == ChunkCells - 1);
					for (int32_t L = 0; L < Col.Layers; ++L)
					{
						const int32_t ci = Col.Grid[(static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers + L];
						if (ci < 0) continue;
						const FCell& C = Cells[ci];
						if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
						if (C.Volume > 0.0)
						{
							MarkWaterCell(ci, false);
							if (bBorderXY && C.Volume >= CellVolumeCm3 - 0.5)
							{
								for (int32_t d = 0; d < 6; ++d)
								{
									if (DirDZ[d] != 0) continue;
									if (FindNeighbourCell(ColIdx, C.Key.X + DirDX[d], C.Key.Y + DirDY[d], C.Key.Z) >= 0) continue;
									const double ResVol = GetNeighbourBaselineVolCached(ci, d);
									if (ResVol > 0.0 && std::fabs(ResVol - C.Volume) > 500.0)
									{
										MarkFluentKey(C.Key, ci); // border water out of equilibrium with the outside reservoir
										break;
									}
								}
							}
						}
						else if (bBorderXY || L == 0 || L == Col.Layers - 1)
						{
							// Border air cell may face a horizontal baseline reservoir outside the active grid.
							if (HasWaterNeighbourOrReservoir(ci)) MarkFluentKey(C.Key, ci);
						}
					}
				}
			}
		}
		RelinkColumnNeighbours();
		++MutationCounter; ++StatsEpoch;
	}

	inline void FSimulation::DeactivateColumn(int32_t ColIdx)
	{
		if (ColIdx < 0 || ColIdx >= static_cast<int32_t>(Columns.size())) return;
		FColumn& Col = Columns[ColIdx];
		if (!Col.bValid) return;

		std::vector<FCellKey> RemovedFluent;
		RemovedFluent.reserve(Fluent.size() / 2 + 16);
		for (int32_t ci : Col.Grid)
		{
			if (ci < 0) continue;
			FCell& C = Cells[ci];
			if (C.Flags & CF_Fluent) RemovedFluent.push_back(C.Key);
			if (!(C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)))
			{
				// Fast path for untouched baseline cells (deep dormant water): no map lookups.
				if ((C.Flags & CF_DeltaStored) || std::fabs(C.Volume - static_cast<double>(C.BaseVol)) > Tuning.DeltaEpsilonCm3)
				{
					SyncDeltaExact(ci);
				}
				if (C.Volume > 0.0)
				{
					Ledger.CurrentVolumeCm3 -= C.Volume;
					Ledger.InitialVolumeCm3 -= C.Volume;
					MarkRenderChunk(C.Key);
				}
			}
			C.bAlive = 0;
			C.Flags = 0;
			FreeCells.push_back(ci);
		}
		if (!RemovedFluent.empty())
		{
			std::sort(RemovedFluent.begin(), RemovedFluent.end());
			RemovedFluent.erase(std::unique(RemovedFluent.begin(), RemovedFluent.end()), RemovedFluent.end());
			for (const FCellKey& K : RemovedFluent) FluentSet.erase(K);
			if (!Fluent.empty())
			{
				std::vector<FFluentEntry> Kept;
				Kept.reserve(Fluent.size());
				for (const FFluentEntry& E : Fluent)
				{
					if (!std::binary_search(RemovedFluent.begin(), RemovedFluent.end(), E.Key)) Kept.push_back(E);
				}
				Fluent.swap(Kept);
			}
		}

		const FCellKey KC{ Col.CX, Col.CY, 0 };
		ColumnMap.erase(KC);
		Col.bValid = false;
		Col.bSleeping = false;
		std::vector<int32_t>().swap(Col.Grid);
		FreeColumns.push_back(ColIdx);

		// Cells of neighbouring active columns that now face this (removed) column may have
		// become frontier against a baseline reservoir: refresh the four shared borders.
		for (int32_t d = 0; d < 6; ++d)
		{
			if (DirDZ[d] != 0) continue;
			const auto It = ColumnMap.find(FCellKey{ Col.CX + DirDX[d], Col.CY + DirDY[d], 0 });
			if (It == ColumnMap.end()) continue;
			const int32_t NColIdx = It->second;
			const FColumn& NCol = Columns[NColIdx];
			// The border line of the neighbour adjacent to the removed column.
			for (int32_t T = 0; T < ChunkCells; ++T)
			{
				const int32_t Lx = (DirDX[d] > 0) ? 0 : ((DirDX[d] < 0) ? ChunkCells - 1 : T);
				const int32_t Ly = (DirDY[d] > 0) ? 0 : ((DirDY[d] < 0) ? ChunkCells - 1 : T);
				for (int32_t L = 0; L < NCol.Layers; ++L)
				{
					const int32_t ci = NCol.Grid[(static_cast<size_t>(Ly) * ChunkCells + Lx) * NCol.Layers + L];
					if (ci < 0) continue;
					const FCell& C = Cells[ci];
					if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
					if (C.Flags & CF_Fluent) continue;
					if (C.Volume <= 0.0)
					{
						if (HasWaterNeighbourOrReservoir(ci))
						{
							MarkFluentKey(C.Key, ci);
							WakeColumn(NColIdx);
						}
					}
					else
					{
						// Dormant full water cell on the border: wake it if the removed column's
						// baseline at this Z is a partial surface with a different head (spill point).
						// (d points from the removed column to this column, so the removed column is at d^1.)
						const double ResVol = GetNeighbourBaselineVolCached(ci, d ^ 1);
						if (ResVol > 0.0 && std::fabs(ResVol - C.Volume) > 500.0)
						{
							MarkFluentKey(C.Key, ci);
							WakeColumn(NColIdx);
						}
					}
				}
			}
		}
		RelinkColumnNeighbours();
		++MutationCounter; ++StatsEpoch;
	}

	// ---------------------------------------------------------------- sleep / wake
	// Stage 5.9: O(1) wake. A sleeping column already has zeroed per-cell accumulators (SleepColumn) and the
	// per-step scratch fields of every fluent cell are re-initialised by Step(); scanning the whole column grid
	// (1024 x layers cells) on every wake was the single most expensive bookkeeping operation while a lake settled.
	inline void FSimulation::WakeColumn(int32_t ColIdx)
	{
		FColumn& Col = Columns[ColIdx];
		if (!Col.bSleeping) return;
		Col.bSleeping = false;
		Col.QuietSteps = 0;
		Col.StepChange = 0.0;
	}

	inline void FSimulation::SleepColumn(int32_t ColIdx)
	{
		FColumn& Col = Columns[ColIdx];
		Col.bSleeping = true;
		Col.QuietSteps = 0;
		for (int32_t ci : Col.Grid)
		{
			if (ci < 0) continue;
			FCell& C = Cells[ci];
			C.OutFlux[0] = C.OutFlux[1] = C.OutFlux[2] = 0.0f;
			C.AbsFlux = 0.0f;
			C.Flags &= static_cast<uint16_t>(~(CF_Changed | CF_WaterfallNext | CF_ConRefill));
			if (C.Flags & CF_Waterfall)
			{
				C.Flags &= static_cast<uint16_t>(~CF_Waterfall);
				MarkRenderChunk(C.Key);
			}
			C.AerationNext = 0.0f;
			C.ImpactNext = 0.0f;
			if (C.Vel[0] * C.Vel[0] + C.Vel[1] * C.Vel[1] + C.Vel[2] * C.Vel[2] < 400.0f)
			{
				C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
				// Calm / sleeping water carries no foam or impact energy (Stage 5.9 derived fields).
				C.Aeration = 0.0f;
				C.ImpactSpeed = 0.0f;
				if (C.Flags & CF_Rapids) C.Flags &= static_cast<uint16_t>(~CF_Rapids);
			}
			if (!(C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid))
				&& ((C.Flags & CF_DeltaStored) || std::fabs(C.Volume - static_cast<double>(C.BaseVol)) > Tuning.DeltaEpsilonCm3))
			{
				SyncDeltaExact(ci);
			}
		}
	}

	// ---------------------------------------------------------------- flux
	inline double FSimulation::GetBankCrestCm(int32_t Idx)
	{
		FCell& C = Cells[Idx];
		if (C.BankCrestCm < -1.0e8f)
		{
			const double Ground = Host ? Host->QueryGroundHeightCm(C.Key.X, C.Key.Y) : 0.0;
			C.BankCrestCm = static_cast<float>(Ground + Tuning.BankFreeboardCm);
		}
		return static_cast<double>(C.BankCrestCm);
	}

	// ---------------------------------------------------------------- Stage 5.3 construction masks
	inline uint16_t FSimulation::GetOutsideConProj(int32_t Idx, int32_t Dir, int32_t Axis)
	{
		FCell& C = Cells[Idx];
		if ((C.BoundConValid & (1u << Dir)) != 0)
		{
			return C.BoundConProj[Dir];
		}
		const uint64_t OutsideMask = Host ? Host->QueryConstructionMask(C.Key.X + DirDX[Dir], C.Key.Y + DirDY[Dir], C.Key.Z + DirDZ[Dir]) : 0ull;
		C.BoundConProj[Dir] = ProjectConstructionFace(OutsideMask, Axis);
		C.BoundConValid = static_cast<uint8_t>(C.BoundConValid | (1u << Dir));
		return C.BoundConProj[Dir];
	}

	inline bool FSimulation::SetCellConMask(int32_t Idx, uint64_t NewMask)
	{
		FCell& C = Cells[Idx];
		C.BoundConValid = 0;
		if (C.ConMask == NewMask)
		{
			return false;
		}
		C.ConMask = NewMask;
		C.ConProj[0] = ProjectConstructionFace(NewMask, 0);
		C.ConProj[1] = ProjectConstructionFace(NewMask, 1);
		C.ConProj[2] = ProjectConstructionFace(NewMask, 2);
		const bool bWasSolid = (C.Flags & CF_ConSolid) != 0;
		const bool bNowSolid = IsConstructionSolidMask(NewMask);
		if (bNowSolid && !bWasSolid)
		{
			// A construction block made this cell solid (>= 50 % of its 25 cm sub-voxels occupied):
			// it becomes a wall. Water in it is displaced and booked like a barrier edit (outflow +
			// debug removed), so the mass ledger stays exact.
			C.Flags |= CF_ConSolid;
			C.Flags &= static_cast<uint16_t>(~CF_ConRefill);
			if (C.Volume > 0.0)
			{
				const double V = C.Volume;
				C.Volume = 0.0;
				Ledger.DebugRemovedCm3 += V;
				Ledger.OutflowCm3 += V;
				Ledger.CurrentVolumeCm3 -= V;
			}
			C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
			C.OutFlux[0] = C.OutFlux[1] = C.OutFlux[2] = 0.0f;
			C.AbsFlux = 0.0f;
			C.StepStartVol = 0.0f;
			if (C.Flags & CF_Waterfall)
			{
				C.Flags &= static_cast<uint16_t>(~CF_Waterfall);
			}
			C.Flags &= static_cast<uint16_t>(~CF_WaterfallNext);
			C.Flags |= CF_Changed;
			WakeColumn(C.Column);
			SyncDeltaExact(Idx);
			MarkRenderChunk(C.Key);
			if ((C.Flags & CF_EventPending) == 0) { const_cast<FCell&>(C).Flags |= CF_EventPending; PendingEventCells.push_back(C.Key); }
			// Wake / re-arm water cells pressing against the new wall so they can rise against it.
			for (int32_t d = 0; d < 6; ++d)
			{
				const int32_t N = FindNeighbourCell(C.Column, C.Key.X + DirDX[d], C.Key.Y + DirDY[d], C.Key.Z + DirDZ[d]);
				if (N < 0)
				{
					continue;
				}
				FCell& NC = Cells[N];
				NC.BoundConValid = static_cast<uint8_t>(NC.BoundConValid & ~(1u << (d ^ 1)));
				if (!(NC.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) && NC.Volume > 0.0)
				{
					MarkWaterCell(N, false);
					WakeColumn(NC.Column);
				}
			}
		}
		else if (!bNowSolid && bWasSolid)
		{
			// The wall is gone: the cell becomes air again; it and its neighbours reopen for flow.
			C.Flags &= static_cast<uint16_t>(~CF_ConSolid);
			C.Flags &= static_cast<uint16_t>(~CF_WaterfallNext);
			C.Flags &= static_cast<uint16_t>(~CF_Channel);
			// Stage 6.0 WATER-FX: mark the reopened cell as construction-refilled so its refill is never classified as
			// a waterfall / plunge (no false mist plumes / spray around floating or moving structures).
			C.Flags |= CF_ConRefill;
			const FCellTerrain T = Host->QueryTerrain(C.Key.X, C.Key.Y, C.Key.Z);
			if (T.bLoaded && !T.bSolid)
			{
				C.BaseVol = static_cast<float>(std::clamp(T.BaselineVolCm3, 0.0, CellVolumeCm3));
				C.BodyType = T.BodyType;
				C.RegionId = T.RegionId;
				if (IsFlowBodyType(T.BodyType))
				{
					C.Flags |= CF_Channel;
				}
			}
			WakeColumn(C.Column);
			if (!(C.Flags & (CF_Solid | CF_Barrier)))
			{
				MarkAirFluent(Idx);
			}
			for (int32_t d = 0; d < 6; ++d)
			{
				const int32_t N = FindNeighbourCell(C.Column, C.Key.X + DirDX[d], C.Key.Y + DirDY[d], C.Key.Z + DirDZ[d]);
				if (N < 0)
				{
					continue;
				}
				FCell& NC = Cells[N];
				NC.BoundConValid = static_cast<uint8_t>(NC.BoundConValid & ~(1u << (d ^ 1)));
				if (!(NC.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)))
				{
					if (NC.Volume > 0.0)
					{
						MarkWaterCell(N, false);
					}
					WakeColumn(NC.Column);
				}
			}
			SyncDeltaExact(Idx);
			MarkRenderChunk(C.Key);
			if ((C.Flags & CF_EventPending) == 0) { const_cast<FCell&>(C).Flags |= CF_EventPending; PendingEventCells.push_back(C.Key); }
		}
		return true;
	}

	inline void FSimulation::OnConstructionChanged(int32_t MinX, int32_t MinY, int32_t MinZ, int32_t MaxX, int32_t MaxY, int32_t MaxZ)
	{
		if (!Host)
		{
			return;
		}
		++ConstructionChangeSerial;
		const int32_t ColX0 = FloorDiv32(MinX);
		const int32_t ColX1 = FloorDiv32(MaxX);
		const int32_t ColY0 = FloorDiv32(MinY);
		const int32_t ColY1 = FloorDiv32(MaxY);
		for (int32_t CY = ColY0; CY <= ColY1; ++CY)
		{
			for (int32_t CX = ColX0; CX <= ColX1; ++CX)
			{
				const auto It = ColumnMap.find(FCellKey{ CX, CY, 0 });
				if (It == ColumnMap.end())
				{
					continue;
				}
				const int32_t ColIdx = It->second;
				FColumn& Col = Columns[ColIdx];
				const int32_t X0 = std::max(MinX, CX * ChunkCells);
				const int32_t X1 = std::min(MaxX, CX * ChunkCells + ChunkCells - 1);
				const int32_t Y0 = std::max(MinY, CY * ChunkCells);
				const int32_t Y1 = std::min(MaxY, CY * ChunkCells + ChunkCells - 1);
				const int32_t Z0 = std::max(MinZ, Col.ZMin);
				const int32_t Z1 = std::min(MaxZ, Col.ZMax);
				if (X0 > X1 || Y0 > Y1 || Z0 > Z1)
				{
					continue;
				}
				bool bColChanged = false;
				for (int32_t Z = Z0; Z <= Z1; ++Z)
				{
					const int32_t L = Z - Col.ZMin;
					for (int32_t Y = Y0; Y <= Y1; ++Y)
					{
						const int32_t Ly = Y - CY * ChunkCells;
						for (int32_t X = X0; X <= X1; ++X)
						{
							const int32_t Lx = X - CX * ChunkCells;
							const int32_t ci = Col.Grid[(static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers + L];
							if (ci < 0)
							{
								continue;
							}
							FCell& C = Cells[ci];
							C.BoundConValid = 0;
							if (C.Flags & CF_Provisional)
							{
								continue; // chunk not loaded: OnChunkReady -> ReevaluateCell / InitCellFresh reads the mask
							}
							const uint64_t NewMask = Host->QueryConstructionMask(X, Y, Z);
							if (SetCellConMask(ci, NewMask))
							{
								bColChanged = true;
							}
							for (int32_t d = 0; d < 6; ++d)
							{
								const int32_t N = FindNeighbourCell(ColIdx, X + DirDX[d], Y + DirDY[d], Z + DirDZ[d]);
								if (N >= 0)
								{
									FCell& NC = Cells[N];
									NC.BoundConValid = static_cast<uint8_t>(NC.BoundConValid & ~(1u << (d ^ 1)));
								}
							}
						}
					}
				}
				if (bColChanged)
				{
					WakeColumn(ColIdx);
				}
			}
		}
		++MutationCounter; ++StatsEpoch;
	}

	inline int32_t FSimulation::CountConstructionSolidCells() const
	{
		int32_t N = 0;
		for (const FCell& C : Cells)
		{
			if (C.bAlive != 0 && (C.Flags & CF_ConSolid) != 0)
			{
				++N;
			}
		}
		return N;
	}

	inline void FSimulation::ProcessEdge(int32_t AIdx, int32_t BIdx, int32_t Dir, double BetaH, double BetaV)
	{
		if (AIdx == BIdx) return;
		FCell& A = Cells[AIdx];
		FCell& B = Cells[BIdx];
		// Stage 5.9 fast paths: two empty cells or two full cells can never exchange water (covers most air-air
		// frontier edges of still lakes / wide shorelines without touching column state or heads).
		if (A.Volume <= 0.0 && B.Volume <= 0.0) return;
		if (A.Volume >= CellVolumeCm3 && B.Volume >= CellVolumeCm3) return;
		if ((A.Flags | B.Flags) & (CF_Solid | CF_Barrier | CF_ConSolid)) return;
		const bool bVertical = (DirDZ[Dir] != 0);
		if (bVertical && !Tuning.bGravity) return;
		const int32_t ColA = A.Column;
		const int32_t ColB = B.Column;
		if (Columns[ColA].bSleeping && Columns[ColB].bSleeping) return;

		const double HeadA = HeadOf(A);
		const double HeadB = HeadOf(B);
		const double Dh = HeadA - HeadB;
		if (std::fabs(Dh) < Tuning.HeadEpsilonCm) return;

		const bool bAtoB = Dh > 0.0;
		const int32_t DonorIdx = bAtoB ? AIdx : BIdx;
		const int32_t RecvIdx = bAtoB ? BIdx : AIdx;
		FCell& D = Cells[DonorIdx];
		FCell& R = Cells[RecvIdx];
		if (D.Volume <= 0.0) return;
		if (R.Volume >= CellVolumeCm3) return;

		// Stage 5.2 bank freeboard confinement: water in a river/stream channel cell may not leave
		// laterally into a non-channel, non-lake neighbour unless its surface exceeds that neighbour's
		// bank crest + BankOverflowHeadCm (crest = neighbour ground + BankFreeboardCm). Normal flow
		// therefore stays inside the carved channel; a player dam / raised level that pushes the
		// surface above the crest overtops and floods the neighbour naturally (mass-conserving).
		if (!bVertical && (D.Flags & CF_Channel) && !(R.Flags & CF_Channel) && !IsLakeBodyType(R.BodyType))
		{
			const double Crest = GetBankCrestCm(RecvIdx);
			if (HeadOf(D) <= Crest + Tuning.BankOverflowHeadCm) return;
		}

		// Stage 5.3 watertight construction: the shared face between the two cells is sealed by
		// construction unless its open area contains a >= 0.5 m x 0.5 m opening; when open, the flux
		// is scaled by the open fraction of the face. Fast path: no construction occupancy in either cell.
		double ConFactor = 1.0;
		if ((D.ConMask | R.ConMask) != 0ull)
		{
			const int32_t ConAxis = bVertical ? 2 : ((DirDY[Dir] != 0) ? 1 : 0);
			ConFactor = ConstructionFaceFactorFromProj(D.ConProj[ConAxis], R.ConProj[ConAxis]);
			if (ConFactor <= 0.0)
			{
				return; // face sealed by construction (< 0.5 m opening or no opening at all)
			}
		}
		const double Beta = (bVertical ? BetaV : BetaH) * ConFactor;
		const double CapFrac = bVertical ? Tuning.MaxVerticalTransferFrac : Tuning.MaxHorizontalTransferFrac;
		double Dv = Beta * CellAreaCm2 * std::fabs(Dh);
		Dv = std::min(Dv, std::min(D.Volume, std::min(CellVolumeCm3 - R.Volume, CapFrac * CellVolumeCm3)));
		if (Dv <= 0.0) return;

		// Wake sleeping columns before mutating them (WakeColumn snapshots StepStartVol).
		if (Columns[ColA].bSleeping) WakeColumn(ColA);
		if (Columns[ColB].bSleeping) WakeColumn(ColB);

		const bool bRecvWasEmpty = (R.Volume <= 0.0);
		const double RecvVolBefore = R.Volume;
		D.Volume -= Dv;
		R.Volume += Dv;

		const int32_t Axis = (DirDZ[Dir] != 0) ? 2 : ((DirDY[Dir] != 0) ? 1 : 0);
		const double Sign = static_cast<double>(DirDX[Dir] + DirDY[Dir] + DirDZ[Dir]); // A -> B along the axis
		D.OutFlux[Axis] += static_cast<float>((bAtoB ? Sign : -Sign) * Dv);
		D.AbsFlux += static_cast<float>(Dv);
		R.AbsFlux += static_cast<float>(Dv);
		D.Flags |= CF_Changed;
		R.Flags |= CF_Changed;
		Columns[ColA].StepChange += Dv;
		if (ColB != ColA) Columns[ColB].StepChange += Dv;

		// Fluent/frontier maintenance. A receiver that was dry becomes water and its non-full air
		// neighbours become frontier cells; a donor that drops from full to partial (e.g. a dormant
		// deep-lake cell next to a dug pit) joins the fluent set together with its frontier.
		if (bRecvWasEmpty || (R.Flags & CF_Fluent) == 0) MarkWaterCell(RecvIdx, false);
		if (D.Volume < CellVolumeCm3 - 0.5 && (D.Flags & CF_Fluent) == 0) MarkWaterCell(DonorIdx, false);
		if (R.BodyType == 0 && D.BodyType != 0)
		{
			R.BodyType = D.BodyType;
			R.RegionId = D.RegionId;
		}

			// Waterfall classification (scratch flags committed at the end of the step).
		// Stage 6.0 WATER-FX: a cell that was just reopened by a moving construction (CF_ConRefill) is refilling from
		// its neighbours - that head difference is NOT a waterfall / plunge. Suppress the classification and the
		// impact-speed / plunge-aeration spike for it (no false waterfall faces, no mist plume cloud around boats,
		// rafts and floating buildings).
		if (Dv >= Tuning.WaterfallMinFluxCm3 && !(R.Flags & CF_ConRefill))
		{
			if (bVertical)
			{
				if (D.Key.Z > R.Key.Z)
				{
					// Downward transfer into R. Falling sheet when R still has room and the cell below R is air.
					const int32_t BelowIdx = FindNeighbourCell(R.Column, R.Key.X, R.Key.Y, R.Key.Z - 1);
					if (BelowIdx >= 0)
					{
						const FCell& Below = Cells[BelowIdx];
						if (!(Below.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) && Below.Volume < 0.5 * CellVolumeCm3 && R.Volume < 0.95 * CellVolumeCm3)
						{
							D.Flags |= CF_WaterfallNext;
							R.Flags |= CF_WaterfallNext;
						}
					}
					// Stage 5.9: gravity impact speed at the plunge pool + plunge-pool aeration (decays in Step).
					// Free-fall speed from the head difference: v = sqrt(2 g dh), dh = donor head - receiver head.
					const double DropCm = std::max(0.0, HeadOf(D) - HeadOf(R));
					const double VImpact = std::min(Tuning.MaxImpactSpeedCmS, std::sqrt(2.0 * Tuning.GravityCmS2 * DropCm));
					if (VImpact > R.ImpactNext) R.ImpactNext = static_cast<float>(VImpact);
					if (VImpact >= Tuning.MinImpactSpeedCmS && DropCm > 20.0)
					{
						if (R.AerationNext < Tuning.PlungeAeration) R.AerationNext = static_cast<float>(Tuning.PlungeAeration);
					}
				}
			}
			else if (std::fabs(Dh) > Tuning.WaterfallLateralHeadCm && RecvVolBefore < 0.05 * CellVolumeCm3)
			{
				// Lateral spill over a lip into a (nearly) empty lower cell.
				D.Flags |= CF_WaterfallNext;
				R.Flags |= CF_WaterfallNext;
				const double VImpact = std::min(Tuning.MaxImpactSpeedCmS, std::sqrt(2.0 * Tuning.GravityCmS2 * std::fabs(Dh)));
				if (VImpact > R.ImpactNext) R.ImpactNext = static_cast<float>(VImpact);
				if (VImpact >= Tuning.MinImpactSpeedCmS && R.AerationNext < Tuning.PlungeAeration)
				{
					R.AerationNext = static_cast<float>(Tuning.PlungeAeration);
				}
			}
		}
	}

	inline void FSimulation::ProcessBoundary(int32_t AIdx, int32_t Dir, double BetaB)
	{
		FCell& A = Cells[AIdx];
		if (A.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) return;
		FColumn& ColA = Columns[A.Column];
		if (ColA.bSleeping) return;
		const bool bVertical = (DirDZ[Dir] != 0);
		// Out-of-grid cells above/below the column are walls: the column's range always covers the
		// full baseline water body (surface + margin above, bed + margin below), so a vertical
		// "reservoir" would only be a truncation artefact (a full cell draining into the same water
		// body below, or a fake inflow at the top edge).
		if (bVertical) return;

		// Stage 5.3 watertight construction: the face towards the out-of-grid neighbour must be open
		// (>= 0.5 m opening) or no water crosses the active-region border there.
		double ConFactor = 1.0;
		{
			const int32_t ConAxis = (DirDY[Dir] != 0) ? 1 : 0;
			const uint16_t OutProj = GetOutsideConProj(AIdx, Dir, ConAxis);
			if (A.ConMask != 0ull || OutProj != 0)
			{
				ConFactor = ConstructionFaceFactorFromProj(A.ConProj[ConAxis], OutProj);
				if (ConFactor <= 0.0)
				{
					return;
				}
			}
		}

		// Outside the active grid horizontally: baseline water acts as a fixed-head reservoir, land is a wall.
		const double ResVol = GetNeighbourBaselineVolCached(AIdx, Dir);
		if (ResVol <= 0.0)
		{
			// Stage 5.2: a dry baseline cell outside the active grid is a wall for land, but a
			// suppressed river channel outside is a drain (zero-head channel): the suppressed reach
			// drains out of the active region instead of pooling against a wall.
			if (!((A.Flags & CF_Channel) && Host->IsSuppressedFlowCell(A.Key.X + DirDX[Dir], A.Key.Y + DirDY[Dir], A.Key.Z + DirDZ[Dir])))
			{
				return;
			}
		}

		const int32_t NZ = A.Key.Z + DirDZ[Dir];
		const double ResHead = CellBottomZ(NZ) + ResVol / CellAreaCm2;
		const double HeadA = HeadOf(A);
		const double Dh = ResHead - HeadA; // > 0: inflow into A
		if (std::fabs(Dh) < Tuning.HeadEpsilonCm) return;

		// Stage 5.2: an outside baseline river must not spill laterally into an active dry meadow cell
		// (non-channel, non-lake) unless the reservoir head exceeds that cell's bank crest + overflow.
		if (Dh > 0.0 && !(A.Flags & CF_Channel) && !IsLakeBodyType(A.BodyType))
		{
			const double Crest = GetBankCrestCm(AIdx);
			if (ResHead <= Crest + Tuning.BankOverflowHeadCm) return;
		}

		const int32_t Axis = bVertical ? 2 : ((DirDY[Dir] != 0) ? 1 : 0);
		const double Sign = static_cast<double>(DirDX[Dir] + DirDY[Dir] + DirDZ[Dir]);

		if (Dh > 0.0)
		{
			double Dv = BetaB * ConFactor * CellAreaCm2 * Dh;
			Dv = std::min(Dv, std::min(CellVolumeCm3 - A.Volume, Tuning.MaxBoundaryTransferFrac * CellVolumeCm3));
			if (Dv <= 0.0) return;
			const double OldVol = A.Volume;
			A.Volume += Dv;
			A.AbsFlux += static_cast<float>(Dv);
			A.Flags |= CF_Changed;
			ColA.StepChange += Dv;
			Ledger.BoundaryInflowCm3 += Dv;
			Ledger.InflowCm3 += Dv;
			Ledger.CurrentVolumeCm3 += Dv;
			if (OldVol <= 0.0 || !(A.Flags & CF_Fluent)) MarkWaterCell(AIdx, false);
			if (Dh > Tuning.WaterfallLateralHeadCm && OldVol < 0.05 * CellVolumeCm3)
			{
				A.Flags |= CF_WaterfallNext;
			}
		}
		else
		{
			double Dv = BetaB * ConFactor * CellAreaCm2 * (-Dh);
			Dv = std::min(Dv, std::min(A.Volume, Tuning.MaxBoundaryTransferFrac * CellVolumeCm3));
			if (Dv <= 0.0) return;
			A.Volume -= Dv;
			A.AbsFlux += static_cast<float>(Dv);
			A.Flags |= CF_Changed;
			ColA.StepChange += Dv;
			A.OutFlux[Axis] += static_cast<float>(Sign * Dv);
			Ledger.BoundaryOutflowCm3 += Dv;
			Ledger.OutflowCm3 += Dv;
			Ledger.CurrentVolumeCm3 -= Dv;
		}
	}

	// ---------------------------------------------------------------- bookkeeping
	inline void FSimulation::BookExternalVolume(FCell& C, double DeltaCm3)
	{
		if (DeltaCm3 == 0.0) return;
		if (DeltaCm3 > 0.0)
		{
			Ledger.DebugInjectedCm3 += DeltaCm3;
			Ledger.InflowCm3 += DeltaCm3;
		}
		else
		{
			Ledger.DebugRemovedCm3 += -DeltaCm3;
			Ledger.OutflowCm3 += -DeltaCm3;
		}
		Ledger.CurrentVolumeCm3 += DeltaCm3;
	}

	inline void FSimulation::TouchEventsFor(const FCell& C)
	{
		// The adapter's flush decides whether the cell actually needs a WaterCellsDelta event
		// (threshold vs baseline / vs last emitted value), including "returned to baseline" resets.
		if ((C.Flags & CF_EventPending) == 0) { const_cast<FCell&>(C).Flags |= CF_EventPending; PendingEventCells.push_back(C.Key); }
	}

	inline void FSimulation::AfterStepCellChanged(int32_t Idx)
	{
		FCell& C = Cells[Idx];
		const FCellKey K = C.Key;
		const double EffBase = EffectiveBase(C);
		const double Dev = C.Volume - EffBase;
		const bool bStored = (C.Flags & CF_DeltaStored) != 0;
		if (std::fabs(Dev) > Tuning.DeltaEpsilonCm3)
		{
			if (!bStored)
			{
				DeltaVolumes[K] = C.Volume;
				C.SyncedDeltaVol = static_cast<float>(C.Volume);
				C.Flags |= CF_DeltaStored;
				MarkDeltaChunk(K);
			}
			else if (std::fabs(C.Volume - static_cast<double>(C.SyncedDeltaVol)) > Tuning.DeltaSyncStepCm3)
			{
				DeltaVolumes[K] = C.Volume;
				C.SyncedDeltaVol = static_cast<float>(C.Volume);
				MarkDeltaChunk(K);
			}
		}
		else if (bStored)
		{
			DeltaVolumes.erase(K);
			C.Flags &= static_cast<uint16_t>(~CF_DeltaStored);
			MarkDeltaChunk(K);
		}
		// Every changed cell is offered to the event coalescer; the adapter filters by threshold
		// and by the last value it sent (so cells returning to baseline are reset on clients too).
		if ((C.Flags & CF_EventPending) == 0) { C.Flags |= CF_EventPending; PendingEventCells.push_back(K); }
		if (std::fabs(C.Volume - static_cast<double>(C.StepStartVol)) > Tuning.RenderDeltaThresholdCm3) MarkRenderChunk(K);
	}

	inline void FSimulation::SyncDeltaExact(int32_t Idx)
	{
		FCell& C = Cells[Idx];
		const FCellKey K = C.Key;
		const double EffBase = EffectiveBase(C);
		const double Dev = C.Volume - EffBase;
		const bool bStored = (C.Flags & CF_DeltaStored) != 0;
		const auto It = DeltaVolumes.find(K);
		if (std::fabs(Dev) > Tuning.DeltaEpsilonCm3)
		{
			const bool bChanged = (It == DeltaVolumes.end()) || (It->second != C.Volume);
			if (bChanged)
			{
				DeltaVolumes[K] = C.Volume;
				MarkDeltaChunk(K);
			}
			C.SyncedDeltaVol = static_cast<float>(C.Volume);
			C.Flags |= CF_DeltaStored;
		}
		else if (bStored || It != DeltaVolumes.end())
		{
			if (It != DeltaVolumes.end())
			{
				DeltaVolumes.erase(It);
				MarkDeltaChunk(K);
			}
			C.Flags &= static_cast<uint16_t>(~CF_DeltaStored);
		}
	}

	// ---------------------------------------------------------------- Stage 5.2: sources + baseline refresh
	inline void FSimulation::InjectSources(double Dt, double BetaH)
	{
		if (Sources.empty() || !Host) return;
		// Per-step pressure cap: the inflow one cell edge can pass with a SourceNormalHeadCm bulge
		// (BetaH * Area * Head). The pressure-limited inlet below usually injects less than this.
		const double CapDv = BetaH * CellAreaCm2 * Tuning.SourceNormalHeadCm;
		if (!(CapDv > 0.0) || !(Dt > 0.0)) return;
		for (size_t si = 0; si < Sources.size(); ++si)
		{
			FSource& S = Sources[si];
			if (!(S.PowerM3s > 0.0) || !(S.MaxHeadCm > -1.0e7)) continue;
			// Stage 5.9: cached column lookup (validated against the recycled index + chunk coords).
			const int32_t SCX = FloorDiv32(S.X);
			const int32_t SCY = FloorDiv32(S.Y);
			int32_t ColIdx = -1;
			if (S.CachedCol >= 0 && S.CachedCol < static_cast<int32_t>(Columns.size()))
			{
				const FColumn& CC = Columns[static_cast<size_t>(S.CachedCol)];
				if (CC.bValid && CC.CX == SCX && CC.CY == SCY && S.CachedCX == SCX && S.CachedCY == SCY) ColIdx = S.CachedCol;
			}
			if (ColIdx < 0)
			{
				const auto ColIt = ColumnMap.find(FCellKey{ SCX, SCY, 0 });
				if (ColIt == ColumnMap.end()) continue; // source outside the active region (fed via boundary reservoirs)
				ColIdx = ColIt->second;
				S.CachedCol = ColIdx;
				S.CachedCX = SCX;
				S.CachedCY = SCY;
			}
			FColumn& Col = Columns[ColIdx];
			const int32_t Lx = S.X - Col.CX * ChunkCells;
			const int32_t Ly = S.Y - Col.CY * ChunkCells;
			const size_t Base = (static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers;
			int32_t StartL = -1;
			double ColHead = S.BaseSurfaceZcm;
			// Stage 5.9: start the top-down scan at the cached highest water layer (+1 margin for water that
			// rose during the last step); -1 (unknown) falls back to a full scan of the column.
			const int32_t ScanTop = (Col.TopWaterLayer >= 0) ? std::min(Col.Layers - 1, Col.TopWaterLayer + 1) : (Col.Layers - 1);
			for (int32_t L = ScanTop; L >= 0; --L)
			{
				const int32_t ci = Col.Grid[Base + L];
				if (ci < 0) continue;
				const FCell& C = Cells[ci];
				if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
				if (C.Volume > 0.0) { StartL = L; ColHead = HeadOf(C); break; }
			}
			if (StartL < 0)
			{
				StartL = S.Z - Col.ZMin;
				if (StartL < 0) StartL = 0;
				if (StartL >= Col.Layers) continue;
				ColHead = std::min(ColHead, CellBottomZ(S.Z));
			}
			// Mode: normal = constant-head inlet at BaseSurface + SourceNormalHeadCm; boost = full
			// pressure up to MaxHeadCm after the column stagnated at its normal cap (dam backwater).
			const double NormalCapHead = S.BaseSurfaceZcm + Tuning.SourceNormalHeadCm;
			if (S.bBoosting && ColHead <= S.BaseSurfaceZcm + Tuning.SourceBoostReleaseCm)
			{
				S.bBoosting = false;
				S.StagnantSteps = 0;
			}
			const double HeadLimit = S.bBoosting ? S.MaxHeadCm : std::min(S.MaxHeadCm, NormalCapHead);
			double Remaining = std::min(S.PowerM3s * 1.0e6 * Dt, CapDv);
			const double HeadRoom = std::max(0.0, HeadLimit - ColHead);
			Remaining = std::min(Remaining, HeadRoom * CellAreaCm2);
			double Injected = 0.0;
			for (int32_t L = StartL; L < Col.Layers && Remaining > 1.0e-6; ++L)
			{
				const int32_t ci = Col.Grid[Base + L];
				if (ci < 0) break;
				FCell& C = Cells[ci];
				if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) break;
				const double Bottom = CellBottomZ(C.Key.Z);
				if (Bottom >= HeadLimit) break;
				const double CellTop = Bottom + CellSizeCm;
				const double HeadNow = C.Volume > 0.0 ? HeadOf(C) : Bottom;
				const double Limit = std::min(HeadLimit, CellTop);
				if (Limit <= HeadNow + 1.0e-9)
				{
					if (C.Volume >= CellVolumeCm3 - 0.5) continue; // full layer: try the next one up
					break;
				}
				double Dv = std::min(Remaining, (Limit - HeadNow) * CellAreaCm2);
				Dv = std::min(Dv, CellVolumeCm3 - C.Volume);
				if (Dv <= 1.0e-6) break;
				if (Columns[C.Column].bSleeping) WakeColumn(C.Column);
				C.Volume += Dv;
				C.AbsFlux += static_cast<float>(Dv);
				C.Flags |= CF_Changed;
				Col.StepChange += Dv;
				Ledger.SourceInflowCm3 += Dv;
				Ledger.InflowCm3 += Dv;
				Ledger.CurrentVolumeCm3 += Dv;
				++SourceInflowEvents;
				MarkWaterCell(ci, true);
				AfterStepCellChanged(ci);
				MarkRenderChunk(C.Key);
				Remaining -= Dv;
				Injected += Dv;
				if (C.Volume < CellVolumeCm3 - 0.5) break; // not filled to the top: no room in the layer above yet
			}
			if (!S.bBoosting)
			{
				if (Injected > 1.0e-6)
				{
					S.StagnantSteps = 0;
				}
				else if (ColHead >= NormalCapHead - 0.05)
				{
					// At the normal cap and nothing can be injected: the downstream reach is blocked
					// (dam / barrier). After a few quiet steps switch to boost so the backwater rises
					// above the banks and floods naturally.
					if (++S.StagnantSteps >= Tuning.SourceBoostStagnantSteps)
					{
						S.bBoosting = true;
						S.StagnantSteps = 0;
					}
				}
				else
				{
					S.StagnantSteps = 0;
				}
			}
		}
	}

	inline void FSimulation::RefreshBaselines()
	{
		if (!Host) return;
		LastRefreshDrained.clear();
		LastRefreshRefilled.clear();
		++RefreshSerial;
		for (FCell& C : Cells)
		{
			if (C.bAlive == 0) continue;
			C.BoundBase[0] = C.BoundBase[1] = C.BoundBase[2] = C.BoundBase[3] = C.BoundBase[4] = C.BoundBase[5] = -1.0f;
			C.BoundConValid = 0;
			C.BankCrestCm = -1.0e9f;
		}
		// The host baseline changed (river sources suppressed / restored):
		//  - a channel cell whose baseline disappears (suppressed source) is drained to 0 volume;
		//  - a previously dry channel cell whose baseline comes back (restored source) is refilled to
		//    its restored baseline;
		//  - every other cell keeps its live volume and only refreshes BaseVol/body classification.
		// Both resets go through SetCellVolumeExternal, so the mass ledger stays exact (removed water
		// is booked as outflow, restored baseline water as inflow - the same convention as a region reset).
		for (int32_t ColIdx = 0; ColIdx < static_cast<int32_t>(Columns.size()); ++ColIdx)
		{
			FColumn& Col = Columns[ColIdx];
			if (!Col.bValid) continue;
			for (int32_t ci : Col.Grid)
			{
				if (ci < 0) continue;
				FCell& C = Cells[ci];
				if (C.Flags & CF_Provisional) continue; // chunk not loaded yet: keep saved state until OnChunkReady
				const FCellTerrain T = Host->QueryTerrain(C.Key.X, C.Key.Y, C.Key.Z);
				if (!T.bLoaded) continue;
				const bool bWasChannel = (C.Flags & CF_Channel) != 0;
				const double OldBase = (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) ? 0.0 : static_cast<double>(C.BaseVol);
				const double NewBase = T.bSolid ? 0.0 : std::clamp(T.BaselineVolCm3, 0.0, CellVolumeCm3);
				if (T.bSolid)
				{
					ReevaluateCell(ci);
					continue;
				}
				const bool bSuppressed = Host->IsCellBaselineSuppressed(C.Key.X, C.Key.Y, C.Key.Z);
				const bool bDrain = (bSuppressed || (bWasChannel && IsFlowBodyType(T.BodyType) && OldBase > 1.0 && NewBase <= 1.0)) && C.Volume > 0.0;
				const bool bRefill = !bSuppressed && bWasChannel && IsFlowBodyType(T.BodyType) && OldBase <= 1.0 && NewBase > 1.0 && C.Volume <= 1.0;
				if (bDrain || bRefill)
				{
					C.Flags &= static_cast<uint16_t>(~CF_Provisional);
					C.BodyType = T.BodyType;
					C.RegionId = T.RegionId;
					if (IsFlowBodyType(T.BodyType)) C.Flags |= CF_Channel;
					const double TargetBase = bSuppressed ? 0.0 : NewBase;
					C.BaseVol = static_cast<float>(TargetBase);
					SetCellVolumeExternal(ci, bDrain ? 0.0 : TargetBase);
					if (bDrain) LastRefreshDrained.push_back(C.Key);
					else LastRefreshRefilled.push_back(C.Key);
				}
				else
				{
					ReevaluateCell(ci);
				}
			}
		}
		// Wake every column that holds water so suppressed / restored river reaches start moving.
		for (int32_t ColIdx = 0; ColIdx < static_cast<int32_t>(Columns.size()); ++ColIdx)
		{
			FColumn& Col = Columns[ColIdx];
			if (!Col.bValid) continue;
			for (int32_t ci : Col.Grid)
			{
				if (ci < 0) continue;
				const FCell& C = Cells[ci];
				if (C.Volume > 0.0 && !(C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)))
				{
					WakeColumn(ColIdx);
					break;
				}
			}
		}
		++MutationCounter; ++StatsEpoch;
	}

	inline void FSimulation::Step()
	{
		if (!Host) return;
		const double DtStep = std::max(1e-4, Tuning.Dt);
		const double BetaHStep = std::clamp(Tuning.Relaxation * Tuning.RateHorizontal * DtStep, 0.0, Tuning.BetaMaxH);
		InjectSources(DtStep, BetaHStep);
		ApplyPendingFluent();

		const double Dt = std::max(1e-4, Tuning.Dt);
		const double BetaH = std::clamp(Tuning.Relaxation * Tuning.RateHorizontal * Dt, 0.0, Tuning.BetaMaxH);
		const double BetaV = std::clamp(Tuning.Relaxation * Tuning.RateVertical * Dt, 0.0, Tuning.BetaMaxV);
		const double BetaB = std::clamp(Tuning.Relaxation * Tuning.RateBoundary * Dt, 0.0, Tuning.BetaMaxB);

		// 1. Reset per-step accumulators; precompute which sleeping columns touch an awake column.
		//    Stage 5.9: uses the cached column neighbour table (no hash lookup per neighbour) and resets only
		//    fluent cells of awake columns. TopWaterLayer is rebuilt in the velocity loop below.
		for (FColumn& Col : Columns)
		{
			if (!Col.bValid) continue;
			if (!Col.bSleeping)
			{
				Col.StepChange = 0.0;
				Col.TopWaterLayer = -1;
			}
			Col.bHasAwakeNeighbour = false;
		}
		for (const FColumn& Col : Columns)
		{
			if (!Col.bValid || Col.bSleeping) continue;
			for (int32_t d = 0; d < 4; ++d)
			{
				const int32_t N = Col.NbrCol[d];
				if (N >= 0 && Columns[static_cast<size_t>(N)].bValid) Columns[static_cast<size_t>(N)].bHasAwakeNeighbour = true;
			}
		}
		for (const FFluentEntry& E : Fluent)
		{
			if (!IsValidEntry(E)) continue;
			FCell& C = Cells[E.Cell];
			if (Columns[C.Column].bSleeping) continue;
			C.OutFlux[0] = C.OutFlux[1] = C.OutFlux[2] = 0.0f;
			C.AbsFlux = 0.0f;
			C.AerationNext = 0.0f;
			C.ImpactNext = 0.0f;
			C.StepStartVol = static_cast<float>(C.Volume);
			C.Flags &= static_cast<uint16_t>(~(CF_Changed | CF_WaterfallNext));
		}

		// 2. Gauss-Seidel edge sweep in deterministic sorted order.
		const size_t FluentCount = Fluent.size();
		for (size_t i = 0; i < FluentCount; ++i)
		{
			const FFluentEntry& E = Fluent[i];
			if (!IsValidEntry(E)) continue;
			const int32_t AIdx = E.Cell;
			const FCellKey KA = Cells[AIdx].Key;
			const int32_t ColIdx = Cells[AIdx].Column;
			if (Cells[AIdx].Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
			{
				const FColumn& ColA = Columns[ColIdx];
				if (ColA.bSleeping && !ColA.bHasAwakeNeighbour) continue;
			}
			for (int32_t d = 0; d < 6; ++d)
			{
				const int32_t NX = KA.X + DirDX[d];
				const int32_t NY = KA.Y + DirDY[d];
				const int32_t NZ = KA.Z + DirDZ[d];
				const int32_t NB = FindNeighbourCell(ColIdx, NX, NY, NZ);
				const bool bPositive = (d == 0 || d == 2 || d == 4);
				if (NB < 0)
				{
					// Outside the active grid: horizontal boundary reservoir or wall
					// (vertical out-of-grid neighbours are walls, see ProcessBoundary).
					ProcessBoundary(AIdx, d, BetaB);
				}
				else if (bPositive || (Cells[NB].Flags & (CF_Fluent | CF_Solid | CF_Barrier | CF_ConSolid)) == 0)
				{
					// Deterministic edge ownership: when both endpoints are fluent the lower-key cell
					// (the positive-direction sweep) owns the edge; an edge touching a non-fluent
					// ("dormant" full water) neighbour is processed from the fluent side in whichever
					// direction it lies, so dormant deep water still feeds adjacent air. Solid and
					// barrier neighbours can never exchange water and are skipped for negative dirs.
					ProcessEdge(AIdx, NB, d, BetaH, BetaV);
				}
			}
		}

		// 3. Velocity (flux + Stage 5.9 energy-slope / rapids kinematics), aeration, waterfall commit,
		//    trim, delta/event/render dirtiness.
		const double KeepVol = std::clamp(Tuning.MinFillToKeep, 0.0, 1.0) * CellVolumeCm3;
		const double TrimVol = (KeepVol > 0.0) ? std::min(KeepVol, VolumeEpsilonCm3) : 0.0;
		const double Smooth = std::clamp(Tuning.VelocitySmoothing, 0.0, 1.0);
		const double MaxSpeed = std::max(1.0, Tuning.MaxFlowSpeedCmS);
		const double InvDtArea = 1.0 / (Dt * CellAreaCm2);
		const double Gravity = Tuning.GravityCmS2;
		const double AerationDecay = std::exp(-Dt / std::max(0.05, Tuning.AerationDecaySeconds));
		for (const FFluentEntry& E : Fluent)
		{
			if (!IsValidEntry(E)) continue;
			FCell& C = Cells[E.Cell];
			FColumn& Col = Columns[C.Column];
			if (Col.bSleeping) continue;

			const bool bTinyTrim = (TrimVol > 0.0 && C.Volume > 0.0 && C.Volume < TrimVol);
			if (C.Volume > 0.0)
			{
				const int32_t Layer = C.Key.Z - Col.ZMin;
				if (Layer > Col.TopWaterLayer) Col.TopWaterLayer = Layer;
			}
			// Stage 5.9 fast path: still cells (no flux, zero velocity, no aeration/impact, no pending state
			// transitions and nothing to trim) skip the whole velocity / smoothing / aeration machinery.
			const bool bStill = (C.AbsFlux <= 0.0f)
				&& (C.Vel[0] == 0.0f && C.Vel[1] == 0.0f && C.Vel[2] == 0.0f)
				&& (C.Aeration <= 0.0f && C.AerationNext <= 0.0f && C.ImpactSpeed <= 0.0f && C.ImpactNext <= 0.0f)
				&& ((C.Flags & (CF_Changed | CF_WaterfallNext | CF_Waterfall | CF_Rapids)) == 0);
			if (bStill && !bTinyTrim) continue;

			// Velocity from the outgoing flux of this step.
			double V[3] = {
				static_cast<double>(C.OutFlux[0]) * InvDtArea,
				static_cast<double>(C.OutFlux[1]) * InvDtArea,
				static_cast<double>(C.OutFlux[2]) * InvDtArea
			};
			// Stage 5.9 energy-slope ("скат") drive: steepest horizontal descent of the free surface gives
			// v = SlopeSpeedFactor * sqrt(2 g dh) (free-fall conversion capped), accelerated further in narrow
			// constrictions (wall neighbours) and thin sheets over steep ground. Added only as an excess over the
			// flux velocity so the mass-conserving flux law (and every existing calibration) is unchanged.
			double MaxDrop = 0.0;
			int32_t DownDir = -1;
			int32_t Walls = 0;
			int32_t Open = 0;
			// Stage 5.9: the energy-slope drive only accelerates water that is actually moving this step
			// (AbsFlux > 0). A puddle sitting at the dead-band equilibrium (no flux) therefore has zero
			// target velocity and its velocity decays to 0 instead of reporting a phantom slope current.
			if (C.Volume > 0.0 && Gravity > 0.0 && C.AbsFlux > 0.0f)
			{
				const double HeadC = HeadOf(C);
				for (int32_t d = 0; d < 4; ++d)
				{
					const int32_t N = FindNeighbourCell(C.Column, C.Key.X + DirDX[d], C.Key.Y + DirDY[d], C.Key.Z);
					if (N < 0)
					{
						if (GetNeighbourBaselineVolCached(E.Cell, d) > 0.0) ++Open; else ++Walls;
						continue;
					}
					const FCell& NC = Cells[N];
					if (NC.Flags & (CF_Solid | CF_Barrier | CF_ConSolid))
					{
						++Walls;
						continue;
					}
					++Open;
					// Receiver head: for a dry cell the water free-falls to its floor (cell bottom).
					const double HeadN = (NC.Volume > 0.0) ? HeadOf(NC) : (CellBottomZ(NC.Key.Z) + std::min(NC.Volume, CellAreaCm2 * 100.0) * (1.0 / CellAreaCm2));
					const double Dh = HeadC - HeadN;
					if (Dh > MaxDrop)
					{
						MaxDrop = Dh;
						DownDir = d;
					}
				}
			}
			double DropForAeration = MaxDrop;
			if (DownDir >= 0 && MaxDrop >= Tuning.SlopeMinDropCm)
			{
				const double FillFrac = C.Volume / CellVolumeCm3;
				double Gain = 1.0;
				if (Walls >= 2 && Open >= 1) Gain += Tuning.ConstrictionBoost * std::min(1.0, 0.5 * static_cast<double>(Walls - 1));
				if (FillFrac < 0.5) Gain += Tuning.SheetRunoffBoost * (1.0 - FillFrac * 2.0);
				const double VGrav = std::min(MaxSpeed, Tuning.SlopeSpeedFactor * std::sqrt(2.0 * Gravity * MaxDrop) * Gain);
				const double HorizNow = std::sqrt(V[0] * V[0] + V[1] * V[1]);
				if (VGrav > HorizNow)
				{
					const double Add = VGrav - HorizNow;
					V[0] += static_cast<double>(DirDX[DownDir]) * Add;
					V[1] += static_cast<double>(DirDY[DownDir]) * Add;
				}
			}
			double Speed = std::sqrt(V[0] * V[0] + V[1] * V[1] + V[2] * V[2]);
			if (Speed > MaxSpeed)
			{
				const double Scale = MaxSpeed / Speed;
				V[0] *= Scale; V[1] *= Scale; V[2] *= Scale;
				Speed = MaxSpeed;
			}
			if (Speed > 0.0 || C.Vel[0] != 0.0f || C.Vel[1] != 0.0f || C.Vel[2] != 0.0f)
			{
				for (int32_t a = 0; a < 3; ++a)
				{
					const double Nv = static_cast<double>(C.Vel[a]) + (V[a] - static_cast<double>(C.Vel[a])) * Smooth;
					C.Vel[a] = static_cast<float>(Nv);
				}
				if (C.Vel[0] * C.Vel[0] + C.Vel[1] * C.Vel[1] + C.Vel[2] * C.Vel[2] < 0.01f)
				{
					C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
				}
			}

			// Waterfall commit (before the aeration pass so CF_Waterfall feeds aeration = 1).
			const bool bNewWf = (C.Flags & CF_WaterfallNext) != 0;
			const bool bOldWf = (C.Flags & CF_Waterfall) != 0;
			if (bNewWf != bOldWf)
			{
				if (bNewWf) C.Flags |= CF_Waterfall;
				else C.Flags &= static_cast<uint16_t>(~CF_Waterfall);
				MarkRenderChunk(C.Key);
			}
			// Stage 5.9: commit aeration / impact speed (sources this step decayed exponentially).
			UpdateFlowFields(E.Cell, Speed, DropForAeration, AerationDecay);

			// Trim tiny remainders (booked as Outflow so the ledger stays exact).
			if (bTinyTrim)
			{
				Ledger.OutflowCm3 += C.Volume;
				Ledger.CurrentVolumeCm3 -= C.Volume;
				C.Volume = 0.0;
				C.Flags |= CF_Changed;
			}

			if (C.Flags & CF_Changed) AfterStepCellChanged(E.Cell);
		}

		// 4. Sleep bookkeeping per column.
		for (int32_t ColIdx = 0; ColIdx < static_cast<int32_t>(Columns.size()); ++ColIdx)
		{
			FColumn& Col = Columns[ColIdx];
			if (!Col.bValid || Col.bSleeping) continue;
			if (Col.StepChange < Tuning.SleepChangeThresholdCm3)
			{
				if (++Col.QuietSteps >= Tuning.SleepQuietSteps) SleepColumn(ColIdx);
			}
			else
			{
				Col.QuietSteps = 0;
			}
		}

		// 5. Drop frontier cells that no longer touch water or a reservoir.
		PruneFluent();
		++StepCount;
		++MutationCounter;
	}

	// Stage 5.9: cached 4-neighbour column table (+X, -X, +Y, -Y) used by the sweep and by sleep propagation.
	inline void FSimulation::RelinkColumnNeighbours()
	{
		for (int32_t i = 0; i < static_cast<int32_t>(Columns.size()); ++i)
		{
			FColumn& Col = Columns[i];
			for (int32_t d = 0; d < 4; ++d) Col.NbrCol[d] = -1;
			if (!Col.bValid) continue;
			for (int32_t d = 0; d < 4; ++d)
			{
				const auto It = ColumnMap.find(FCellKey{ Col.CX + DirDX[d], Col.CY + DirDY[d], 0 });
				Col.NbrCol[d] = (It == ColumnMap.end()) ? -1 : It->second;
			}
		}
	}

	// Stage 5.9: commits / decays per-cell aeration (foam, turbulence) and impact speed.
	// Decay = exp(-dt / AerationDecaySeconds) is precomputed once per step by the caller.
	inline void FSimulation::UpdateFlowFields(int32_t Idx, double SpeedCmS, double MaxDrop, double Decay)
	{
		FCell& C = Cells[Idx];
		double Target = static_cast<double>(C.AerationNext);
		if (C.Volume > 0.0)
		{
			if (Tuning.bGravity)
			{
				const double SlopeA = std::clamp((MaxDrop - Tuning.AerationDropStartCm) / std::max(1.0, Tuning.AerationDropFullCm - Tuning.AerationDropStartCm), 0.0, 1.0);
				const double SpeedA = std::clamp((SpeedCmS - Tuning.AerationSpeedStartCmS) / std::max(1.0, Tuning.AerationSpeedFullCmS - Tuning.AerationSpeedStartCmS), 0.0, 1.0);
				Target = std::max(Target, std::max(SlopeA, SpeedA));
			}
			if ((C.Flags & CF_Waterfall) != 0) Target = std::max(Target, 1.0);
		}
		if ((C.Flags & CF_ConRefill) && C.Volume >= CellVolumeCm3 - 0.5) C.Flags &= static_cast<uint16_t>(~CF_ConRefill);
		double A = std::max(Target, static_cast<double>(C.Aeration) * Decay);
		if (A < 0.002) A = 0.0;
		C.Aeration = static_cast<float>(std::clamp(A, 0.0, 1.0));
		double Imp = std::max(static_cast<double>(C.ImpactNext), static_cast<double>(C.ImpactSpeed) * Decay);
		if (Imp < 1.0) Imp = 0.0;
		C.ImpactSpeed = static_cast<float>(std::min(Imp, Tuning.MaxImpactSpeedCmS));
		const bool bRapids = C.Aeration >= static_cast<float>(Tuning.RapidsAerationThreshold);
		const bool bWasRapids = (C.Flags & CF_Rapids) != 0;
		if (bRapids != bWasRapids)
		{
			if (bRapids) C.Flags |= CF_Rapids; else C.Flags &= static_cast<uint16_t>(~CF_Rapids);
			MarkRenderChunk(C.Key);
		}
	}

	// ---------------------------------------------------------------- edits
	inline void FSimulation::CollectAirCellsInSphere(double Cx, double Cy, double Cz, double RadiusCm, std::vector<int32_t>& Out) const
	{
		Out.clear();
		const double R2 = RadiusCm * RadiusCm;
		for (const auto& KV : ColumnMap)
		{
			const FColumn& Col = Columns[KV.second];
			for (int32_t Ly = 0; Ly < ChunkCells; ++Ly)
			{
				for (int32_t Lx = 0; Lx < ChunkCells; ++Lx)
				{
					const int32_t WX = Col.CX * ChunkCells + Lx;
					const int32_t WY = Col.CY * ChunkCells + Ly;
					const double DXc = (static_cast<double>(WX) * CellSizeCm + 50.0) - Cx;
					const double DYc = (static_cast<double>(WY) * CellSizeCm + 50.0) - Cy;
					const double DXY2 = DXc * DXc + DYc * DYc;
					if (DXY2 > R2) continue;
					const size_t Base = (static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers;
					for (int32_t L = 0; L < Col.Layers; ++L)
					{
						const int32_t ci = Col.Grid[Base + L];
						if (ci < 0) continue;
						const FCell& C = Cells[ci];
						if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
						const double DZc = (CellBottomZ(C.Key.Z) + 50.0) - Cz;
						if (DXY2 + DZc * DZc <= R2) Out.push_back(ci);
					}
				}
			}
		}
		std::sort(Out.begin(), Out.end(), [this](int32_t A, int32_t B) { return Cells[A].Key < Cells[B].Key; });
	}

	inline void FSimulation::CollectAllCellsInSphere(double Cx, double Cy, double Cz, double RadiusCm, std::vector<int32_t>& Out) const
	{
		Out.clear();
		const double R2 = RadiusCm * RadiusCm;
		for (const auto& KV : ColumnMap)
		{
			const FColumn& Col = Columns[KV.second];
			for (int32_t Ly = 0; Ly < ChunkCells; ++Ly)
			{
				for (int32_t Lx = 0; Lx < ChunkCells; ++Lx)
				{
					const int32_t WX = Col.CX * ChunkCells + Lx;
					const int32_t WY = Col.CY * ChunkCells + Ly;
					const double DXc = (static_cast<double>(WX) * CellSizeCm + 50.0) - Cx;
					const double DYc = (static_cast<double>(WY) * CellSizeCm + 50.0) - Cy;
					const double DXY2 = DXc * DXc + DYc * DYc;
					if (DXY2 > R2) continue;
					const size_t Base = (static_cast<size_t>(Ly) * ChunkCells + Lx) * Col.Layers;
					for (int32_t L = 0; L < Col.Layers; ++L)
					{
						const int32_t ci = Col.Grid[Base + L];
						if (ci < 0) continue;
						const double DZc = (CellBottomZ(Cells[ci].Key.Z) + 50.0) - Cz;
						if (DXY2 + DZc * DZc <= R2) Out.push_back(ci);
					}
				}
			}
		}
		std::sort(Out.begin(), Out.end(), [this](int32_t A, int32_t B) { return Cells[A].Key < Cells[B].Key; });
	}

	inline double FSimulation::InjectWater(double Cx, double Cy, double Cz, double RadiusCm, double AmountCm3)
	{
		if (!Host || AmountCm3 <= 0.0) return 0.0;
		FlushAllPendingActivations();
		std::vector<int32_t> Hits;
		CollectAirCellsInSphere(Cx, Cy, Cz, std::max(1.0, RadiusCm), Hits);
		double TotalCap = 0.0;
		for (int32_t ci : Hits)
		{
			const double Cap = CellVolumeCm3 - Cells[ci].Volume;
			if (Cap > 0.0) TotalCap += Cap;
		}
		const double Add = std::min(AmountCm3, TotalCap);
		if (Add <= 0.0 || TotalCap <= 0.0) return 0.0;
		double Added = 0.0;
		for (int32_t ci : Hits)
		{
			FCell& C = Cells[ci];
			const double Cap = CellVolumeCm3 - C.Volume;
			if (Cap <= 0.0) continue;
			const double Dv = Add * (Cap / TotalCap);
			C.Volume += Dv;
			C.AbsFlux += static_cast<float>(Dv);
			Ledger.DebugInjectedCm3 += Dv;
			Ledger.InflowCm3 += Dv;
			Ledger.CurrentVolumeCm3 += Dv;
			Columns[C.Column].StepChange += Dv;
			MarkWaterCell(ci, true);
			WakeColumn(C.Column);
			SyncDeltaExact(ci);
			MarkRenderChunk(C.Key);
			TouchEventsFor(C);
			Added += Dv;
		}
		++MutationCounter; ++StatsEpoch;
		return Added;
	}

	inline double FSimulation::DrainWater(double Cx, double Cy, double Cz, double RadiusCm)
	{
		if (!Host) return 0.0;
		FlushAllPendingActivations();
		std::vector<int32_t> Hits;
		CollectAirCellsInSphere(Cx, Cy, Cz, std::max(1.0, RadiusCm), Hits);
		double Removed = 0.0;
		for (int32_t ci : Hits)
		{
			FCell& C = Cells[ci];
			if (C.Volume <= 0.0) continue;
			const double V = C.Volume;
			C.Volume = 0.0;
			C.StepStartVol = 0.0f;
			C.AbsFlux += static_cast<float>(V);
			Removed += V;
			Ledger.DebugRemovedCm3 += V;
			Ledger.OutflowCm3 += V;
			Ledger.CurrentVolumeCm3 -= V;
			if (C.Flags & CF_Waterfall) { C.Flags &= static_cast<uint16_t>(~CF_Waterfall); MarkRenderChunk(C.Key); }
			MarkAirFluent(ci);
			WakeColumn(C.Column);
			SyncDeltaExact(ci);
			MarkRenderChunk(C.Key);
			TouchEventsFor(C);
		}
		++MutationCounter; ++StatsEpoch;
		return Removed;
	}

	inline bool FSimulation::SetBarrierCell(const FCellKey& K, uint8_t Kind)
	{
		if (Barriers.find(K) != Barriers.end()) return false;
		Barriers[K] = Kind;
		const int32_t ci = FindActiveCell(K.X, K.Y, K.Z);
		if (ci >= 0)
		{
			FCell& C = Cells[ci];
			C.Flags |= CF_Barrier;
			if (C.Volume > 0.0)
			{
				const double V = C.Volume;
				C.Volume = 0.0;
				Ledger.DebugRemovedCm3 += V;
				Ledger.OutflowCm3 += V;
				Ledger.CurrentVolumeCm3 -= V;
				C.Flags |= CF_Changed;
			}
			C.Vel[0] = C.Vel[1] = C.Vel[2] = 0.0f;
			C.OutFlux[0] = C.OutFlux[1] = C.OutFlux[2] = 0.0f;
			C.AbsFlux = 0.0f;
			C.StepStartVol = 0.0f;
			if (C.Flags & CF_Waterfall) { C.Flags &= static_cast<uint16_t>(~CF_Waterfall); MarkRenderChunk(K); }
			C.Flags &= static_cast<uint16_t>(~CF_WaterfallNext);
			SyncDeltaExact(ci);
			MarkRenderChunk(K);
			if ((C.Flags & CF_EventPending) == 0) { C.Flags |= CF_EventPending; PendingEventCells.push_back(K); }
			WakeColumn(C.Column);
		}
		++MutationCounter; ++StatsEpoch;
		return true;
	}

	inline bool FSimulation::ClearBarrierCell(const FCellKey& K)
	{
		const auto It = Barriers.find(K);
		if (It == Barriers.end()) return false;
		Barriers.erase(It);
		const int32_t ci = FindActiveCell(K.X, K.Y, K.Z);
		if (ci >= 0)
		{
			FCell& C = Cells[ci];
			C.Flags &= static_cast<uint16_t>(~CF_Barrier);
			if (!(C.Flags & CF_Solid))
			{
				WakeColumn(C.Column);
				if (C.Volume > 0.0) MarkWaterCell(ci, true);
				else MarkAirFluent(ci);
				SyncDeltaExact(ci);
				// Water may have been backed up against the dam: wake the neighbours too.
				for (int32_t d = 0; d < 6; ++d)
				{
					const int32_t N = FindNeighbourCell(C.Column, K.X + DirDX[d], K.Y + DirDY[d], K.Z + DirDZ[d]);
					if (N >= 0 && !(Cells[N].Flags & (CF_Solid | CF_Barrier | CF_ConSolid))) WakeColumn(Cells[N].Column);
				}
			}
			MarkRenderChunk(K);
			if ((C.Flags & CF_EventPending) == 0) { C.Flags |= CF_EventPending; PendingEventCells.push_back(K); }
		}
		++MutationCounter; ++StatsEpoch;
		return true;
	}

	inline int32_t FSimulation::AddBarriers(double Cx, double Cy, double Cz, double RadiusCm, uint8_t Kind, std::vector<FCellKey>& OutChanged)
	{
		OutChanged.clear();
		if (!Host) return 0;
		FlushAllPendingActivations();
		std::vector<int32_t> Hits;
		CollectAllCellsInSphere(Cx, Cy, Cz, std::max(1.0, RadiusCm), Hits);
		for (int32_t ci : Hits)
		{
			const FCellKey K = Cells[ci].Key;
			if (SetBarrierCell(K, Kind)) OutChanged.push_back(K);
		}
		std::sort(OutChanged.begin(), OutChanged.end());
		return static_cast<int32_t>(OutChanged.size());
	}

	inline int32_t FSimulation::RemoveBarriers(double Cx, double Cy, double Cz, double RadiusCm, std::vector<FCellKey>& OutChanged)
	{
		OutChanged.clear();
		if (!Host) return 0;
		const double R2 = RadiusCm * RadiusCm;
		std::vector<FCellKey> Matching;
		for (const auto& KV : Barriers)
		{
			const double DXc = (static_cast<double>(KV.first.X) * CellSizeCm + 50.0) - Cx;
			const double DYc = (static_cast<double>(KV.first.Y) * CellSizeCm + 50.0) - Cy;
			const double DZc = (static_cast<double>(KV.first.Z) * CellSizeCm + 50.0) - Cz;
			if (DXc * DXc + DYc * DYc + DZc * DZc <= R2) Matching.push_back(KV.first);
		}
		std::sort(Matching.begin(), Matching.end());
		for (const FCellKey& K : Matching)
		{
			if (ClearBarrierCell(K)) OutChanged.push_back(K);
		}
		return static_cast<int32_t>(OutChanged.size());
	}

	// ---------------------------------------------------------------- terrain coupling
	inline void FSimulation::OnChunkReady(int32_t ChunkX, int32_t ChunkY, int32_t ChunkZ)
	{
		if (!Host) return;
		const auto It = ColumnMap.find(FCellKey{ ChunkX, ChunkY, 0 });
		if (It == ColumnMap.end()) return;
		const int32_t ColIdx = It->second;
		FColumn& Col = Columns[ColIdx];
		// Layer range of this 32 m chunk inside the column.
		const int32_t ZLo = ChunkZ * ChunkCells;
		const int32_t ZHi = ZLo + ChunkCells - 1;
		const int32_t LStart = std::max(0, ZLo - Col.ZMin);
		const int32_t LEnd = std::min(Col.Layers - 1, ZHi - Col.ZMin);
		if (LStart > LEnd) return;
		for (int32_t XY = 0; XY < ChunkCells * ChunkCells; ++XY)
		{
			for (int32_t L = LStart; L <= LEnd; ++L)
			{
				const int32_t ci = Col.Grid[static_cast<size_t>(XY) * Col.Layers + L];
				if (ci < 0) continue;
				ReevaluateCell(ci);
			}
		}
		++MutationCounter; ++StatsEpoch;
	}

	inline void FSimulation::ReevaluateCellKey(const FCellKey& K)
	{
		const int32_t ci = FindActiveCell(K.X, K.Y, K.Z);
		if (ci >= 0) ReevaluateCell(ci);
		++MutationCounter; ++StatsEpoch;
	}

	inline void FSimulation::TouchCellKey(const FCellKey& K)
	{
		const int32_t ci = FindActiveCell(K.X, K.Y, K.Z);
		if (ci < 0) return;
		FCell& C = Cells[ci];
		if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) return;
		WakeColumn(C.Column);
		if (C.Volume > 0.0) MarkWaterCell(ci, true);
		else MarkAirFluent(ci);
		++MutationCounter; ++StatsEpoch;
	}

	// ---------------------------------------------------------------- deltas
	inline void FSimulation::SetCellVolumeExternal(int32_t Idx, double NewVol)
	{
		FCell& C = Cells[Idx];
		NewVol = std::clamp(NewVol, 0.0, CellVolumeCm3);
		if (C.Flags & (CF_ConSolid | CF_Barrier))
		{
			NewVol = 0.0; // construction-solid / barrier cells can never hold water
		}
		const double Diff = NewVol - C.Volume;
		if (Diff == 0.0) return;
		BookExternalVolume(C, Diff);
		C.Volume = NewVol;
		C.StepStartVol = static_cast<float>(NewVol);
		C.AbsFlux += static_cast<float>(std::fabs(Diff));
		C.Flags |= CF_Changed;
		if (!(C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)))
		{
			if (NewVol > 0.0) MarkWaterCell(Idx, false);
			else MarkAirFluent(Idx);
			WakeColumn(C.Column);
		}
		SyncDeltaExact(Idx);
		MarkRenderChunk(C.Key);
	}

	inline bool FSimulation::ApplyDeltaCell(const FCellKey& K, double Vol, bool bMarkDeltaDirty)
	{
		if (!Host) return false;
		Vol = std::clamp(Vol, 0.0, CellVolumeCm3);
		bool bChanged = false;
		const int32_t ci = FindActiveCell(K.X, K.Y, K.Z);
		if (ci >= 0)
		{
			FCell& C = Cells[ci];
			if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid))
			{
				// No water can live here; drop stale override.
				const auto It = DeltaVolumes.find(K);
				if (It != DeltaVolumes.end())
				{
					DeltaVolumes.erase(It);
					if (bMarkDeltaDirty) MarkDeltaChunk(K);
					bChanged = true;
				}
				C.Flags &= static_cast<uint16_t>(~CF_DeltaStored);
				MarkRenderChunk(K);
				return bChanged;
			}
			if (C.Volume != Vol)
			{
				const double Old = C.Volume;
				BookExternalVolume(C, Vol - Old);
				C.Volume = Vol;
				C.StepStartVol = static_cast<float>(Vol);
				C.AbsFlux += static_cast<float>(std::fabs(Vol - Old));
				C.Flags |= CF_Changed;
				if (Vol > 0.0) MarkWaterCell(ci, false);
				else MarkAirFluent(ci);
				WakeColumn(C.Column);
				SyncDeltaExact(ci);
				MarkRenderChunk(K);
				bChanged = true;
			}
			return bChanged;
		}
		// Not materialised: store the override for activation time.
		const bool bBarrier = Barriers.find(K) != Barriers.end();
		const double Base = bBarrier ? 0.0 : std::clamp(Host->QueryBaselineVolCm3(K.X, K.Y, K.Z), 0.0, CellVolumeCm3);
		const auto It = DeltaVolumes.find(K);
		if (!bBarrier && std::fabs(Vol - Base) > Tuning.DeltaEpsilonCm3)
		{
			if (It == DeltaVolumes.end() || It->second != Vol)
			{
				DeltaVolumes[K] = Vol;
				if (bMarkDeltaDirty) MarkDeltaChunk(K);
				bChanged = true;
			}
		}
		else if (It != DeltaVolumes.end())
		{
			DeltaVolumes.erase(It);
			if (bMarkDeltaDirty) MarkDeltaChunk(K);
			bChanged = true;
		}
		return bChanged;
	}

	inline void FSimulation::ResetChunkToBaseline(const FChunkKey& Chunk)
	{
		if (!Host) return;
		const auto It = ColumnMap.find(FCellKey{ Chunk.X, Chunk.Y, 0 });
		if (It != ColumnMap.end())
		{
			const int32_t ColIdx = It->second;
			FColumn& Col = Columns[ColIdx];
			const int32_t ZLo = Chunk.Z * ChunkCells;
			const int32_t LStart = std::max(0, ZLo - Col.ZMin);
			const int32_t LEnd = std::min(Col.Layers - 1, ZLo + ChunkCells - 1 - Col.ZMin);
			for (int32_t XY = 0; XY < ChunkCells * ChunkCells; ++XY)
			{
				for (int32_t L = LStart; L <= LEnd; ++L)
				{
					const int32_t ci = Col.Grid[static_cast<size_t>(XY) * Col.Layers + L];
					if (ci < 0) continue;
					FCell& C = Cells[ci];
					if (C.Flags & (CF_Solid | CF_Barrier | CF_ConSolid)) continue;
					const double Target = static_cast<double>(C.BaseVol);
					if (std::fabs(C.Volume - Target) > 1e-6)
					{
						SetCellVolumeExternal(ci, Target);
					}
					else if (C.Flags & CF_DeltaStored)
					{
						SyncDeltaExact(ci);
					}
				}
			}
		}
		// Drop overrides of non-materialised cells in this chunk.
		std::vector<FCellKey> ToErase;
		for (const auto& KV : DeltaVolumes)
		{
			if (KV.first.X >= Chunk.X * ChunkCells && KV.first.X < (Chunk.X + 1) * ChunkCells
				&& KV.first.Y >= Chunk.Y * ChunkCells && KV.first.Y < (Chunk.Y + 1) * ChunkCells
				&& KV.first.Z >= Chunk.Z * ChunkCells && KV.first.Z < (Chunk.Z + 1) * ChunkCells)
			{
				if (FindActiveCell(KV.first.X, KV.first.Y, KV.first.Z) < 0) ToErase.push_back(KV.first);
			}
		}
		for (const FCellKey& K : ToErase)
		{
			DeltaVolumes.erase(K);
			MarkDeltaChunk(K);
		}
		++MutationCounter; ++StatsEpoch;
	}

	inline void FSimulation::ComputeCounts(int32_t& OutActiveCells, int32_t& OutWaterCells, int32_t& OutWaterfalls, int32_t& OutSleepingColumns, int32_t& OutActiveColumns) const
	{
		OutActiveCells = OutWaterCells = OutWaterfalls = OutSleepingColumns = OutActiveColumns = 0;
		for (const FColumn& Col : Columns)
		{
			if (!Col.bValid) continue;
			++OutActiveColumns;
			if (Col.bSleeping) ++OutSleepingColumns;
		}
		for (const FCell& C : Cells)
		{
			if (!C.bAlive) continue;
			++OutActiveCells;
			if (C.Volume > 0.0) ++OutWaterCells;
			if (C.Flags & CF_Waterfall) ++OutWaterfalls;
		}
	}

} // namespace ExoWaterCore
