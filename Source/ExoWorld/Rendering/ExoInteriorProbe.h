// ExoWorld Stage 5.8 (Agent LIGHT-INTERIOR) - interior / cave sky-visibility probe.
//
// Why this exists: the Stage 5.6 lighting rig lights the world with a shadow-casting sun / moon key light plus a
// real-time-capture sky light (ambient) and Lumen GI. Voxel terrain is drawn with runtime ProceduralMeshComponents
// (no mesh distance field -> not in the Lumen scene / Global SDF) and structure blocks are runtime ISM instances, so
// the ambient sky light (and the Lumen indirect fed by it) has no idea that a cave roof or a closed room blocks the
// sky. Direct sun/moon shadows (VSM) DO work on PMCs and ISMs, so the only leaked light inside is ambient.
//
// This module casts a small cosine-weighted fan of upward rays from the local camera against the loaded voxel SDF
// chunks (UExoChunkSubsystem::SampleLoadedSdfCm) and the construction occupancy lattices (FExoStructure::CellToBlock
// via a 3D-DDA walk in the structure's local lattice), and turns the visible-sky fraction into a smooth skylight
// multiplier (1 = open sky .. InteriorMinSky = deep cave / closed room). AExoWorldEnvironment multiplies the sky
// light intensity by that factor and caps the daytime auto-exposure max EV while enclosed, so interiors stay dark
// while outdoor frames are untouched (factor is exactly 1.0 whenever open sky is visible).
//
// All geometry / curve / smoothing helpers are pure (no world access) and covered by ExoInterior::SelfTests.
// Integrator: #include "Rendering/ExoInteriorProbe.h" and call ExoInterior::SelfTests(Pass, Fail) from
// ExoSelfTestCommandlet (same pattern as ExoSky::SelfTests).
#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

class UWorld;
struct FExoStructure;

namespace ExoInterior
{
	/** One upward hemisphere probe ray: world-space unit direction (+Z up) and its cosine (projected solid angle) weight. */
	struct FProbeRay
	{
		FVector Dir = FVector::UpVector;
		float Weight = 1.0f;
	};

	/** Number of rays cast per probe: 1 zenith + 4 at 60 deg elevation + 8 at 25 deg elevation = 13. */
	constexpr int32 NumProbeRays = 13;

	/** Default hemisphere fan: straight up (weight 1) + ring at 60 deg elevation x4 + ring at 25 deg elevation x8, weight = sin(elevation). */
	EXOWORLD_API void BuildProbeRays(TArray<FProbeRay>& OutRays);

	/** Weighted fraction of unoccluded rays: 1 = open sky, 0 = sky fully blocked. Occluded must have >= Rays.Num() entries (missing = unoccluded). */
	EXOWORLD_API float ComputeVisibility01(const TArray<FProbeRay>& Rays, const TArray<bool>& Occluded);

	/**
	 * Maps sky visibility to the skylight multiplier: MinSky + (1 - MinSky) * smoothstep(VisLow, VisHigh, Visibility01).
	 * Visibility 1 (open sky) -> exactly 1.0; visibility 0 (fully enclosed) -> MinSky.
	 */
	EXOWORLD_API float ComputeSkyFactor(float Visibility01, float MinSky, float VisLow = 0.05f, float VisHigh = 0.65f);

	/** Enclosure amount 0..1 from the skylight factor: 0 at open sky (factor >= 1) .. 1 at full enclosure (factor <= MinSky). */
	EXOWORLD_API float ComputeEnclosure01(float SkyFactor, float MinSky);

	/**
	 * Daytime auto-exposure max EV while enclosed: lerps BaseMaxEV -> min(BaseMaxEV, max(BaseMinEV + 0.5, ExposureCapEV))
	 * with Enclosure01. Night bands (MaxEV <= cap) are unchanged; ExposureCapEV <= 0 disables; never below BaseMinEV + 0.5.
	 */
	EXOWORLD_API float ComputeExposureMaxEV(float BaseMaxEV, float BaseMinEV, float Enclosure01, float ExposureCapEV);

	/** Frame-rate independent exponential smoothing toward Target (no overshoot). DeltaSeconds is clamped to [0, 0.25]; dt <= 0 is a no-op. */
	EXOWORLD_API float SmoothFactor(float Current, float Target, float DeltaSeconds, float TauSeconds);

	/** Quantises Factor to Step (default 0.005) and clamps to [0, 1]; idempotent. */
	EXOWORLD_API float QuantizeFactor(float Factor, float Step = 0.005f);

	/** True when a block def id is see-through for sky visibility (glass family: greenhouse roofs / windows do not block sky). */
	EXOWORLD_API bool IsSkyTransparentBlock(FName DefId);

	/** Slab clip of a local-space ray against an axis-aligned local box [Min, Max]. TMin is clamped >= 0; returns false on miss. */
	EXOWORLD_API bool ClipRaySlabLocal(const FVector& Origin, const FVector& Dir, const FVector& Min, const FVector& Max, double& InOutTMin, double& InOutTMax);

	/**
	 * 3D-DDA walk of lattice cells (size CellCm) along a local-space ray from TMin..TMax. Calls CellOpaque per visited cell
	 * (including the entry cell); returns true and OutT = entry distance when a cell reports opaque.
	 */
	EXOWORLD_API bool WalkCellsRay(const FVector& LocalOriginCm, const FVector& LocalDir, double TMin, double TMax, float CellCm,
		const TFunctionRef<bool(const FIntVector&)>& CellOpaque, double& OutT);

	/** Local-space cm bounds of a structure's occupied cells (from CellToBlock); returns false when the occupancy is empty. */
	EXOWORLD_API bool ComputeStructureLocalBounds(const FExoStructure& S, FVector& OutMinCm, FVector& OutMaxCm);

	/**
	 * Ray vs one structure using precomputed local bounds: transforms the world ray into the structure lattice and DDA-walks
	 * CellToBlock. Glass blocks are skipped. Stale occupancy entries (invalid block index) are ignored.
	 */
	EXOWORLD_API bool ProbeStructureOccludedWithBounds(const FExoStructure& S, const FVector& LocalMinCm, const FVector& LocalMaxCm, float CellCm,
		const FVector& WorldOriginCm, const FVector& WorldDir, double MaxDistCm, double& OutT);

	/** Convenience overload that computes the local bounds itself. */
	EXOWORLD_API bool ProbeStructureOccluded(const FExoStructure& S, const FVector& WorldOriginCm, const FVector& WorldDir, double MaxDistCm, double& OutT);

	/**
	 * World probe (game thread, local player only): casts NumProbeRays upward rays of length RayLengthCm from ViewLocationCm
	 * against loaded voxel chunk SDFs (adaptive step: MinStepCm..MaxStepCm, sphere-trace by SDF clearance * 0.5) and all
	 * construction structures. Returns the weighted sky visibility 0..1. Optional out counters for debug / QA.
	 */
	EXOWORLD_API float ProbeSkyVisibility(UWorld* World, const FVector& ViewLocationCm, float RayLengthCm, float MinStepCm, float MaxStepCm,
		int32* OutOccludedRays = nullptr, int32* OutTotalRays = nullptr);

	/** Selftest helper: fills Pass/Fail lines (labels prefixed "Interior:"). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
