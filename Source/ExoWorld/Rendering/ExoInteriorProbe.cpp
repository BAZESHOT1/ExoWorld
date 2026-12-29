// ExoWorld Stage 5.8 (Agent LIGHT-INTERIOR) - interior / cave sky-visibility probe (see ExoInteriorProbe.h).

#include "Rendering/ExoInteriorProbe.h"

#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoGridMath.h"
#include "Engine/World.h"
#include "World/ExoChunkSubsystem.h"

namespace
{
	constexpr double ProbeSlabEps = 1.0e-9;
}

namespace ExoInterior
{
	// ============================================================================
	// Pure helpers
	// ============================================================================
	void BuildProbeRays(TArray<FProbeRay>& OutRays)
	{
		OutRays.Reset();
		OutRays.Reserve(NumProbeRays);

		// Zenith ray: projected solid angle weight cos(0) = 1.
		FProbeRay Zenith;
		Zenith.Dir = FVector::UpVector;
		Zenith.Weight = 1.0f;
		OutRays.Add(Zenith);

		// Ring of Count rays at the given elevation with an azimuth phase offset. Cosine-weighted hemisphere integral:
		// irradiance ~ sum L_i * cos(theta_i) * dOmega_i with cos(theta) = sin(elevation); every ray on a ring shares
		// the same elevation (same dOmega), so per-ray weight = sin(elevation) = Dir.Z.
		auto AddRing = [&OutRays](float ElevationDeg, int32 Count, float AzimuthOffsetDeg)
		{
			const float El = FMath::DegreesToRadians(ElevationDeg);
			const float CosEl = FMath::Cos(El);
			const float SinEl = FMath::Sin(El);
			const float Weight = FMath::Max(SinEl, 0.0f);
			for (int32 i = 0; i < Count; ++i)
			{
				const float Az = FMath::DegreesToRadians(AzimuthOffsetDeg + 360.0f * static_cast<float>(i) / static_cast<float>(Count));
				FProbeRay Ray;
				Ray.Dir = FVector(CosEl * FMath::Cos(Az), CosEl * FMath::Sin(Az), SinEl);
				Ray.Weight = Weight;
				OutRays.Add(Ray);
			}
		};
		// Upper ring at 60 deg elevation (near-overhead roof / cave ceiling), lower ring at 25 deg (walls / overhangs / shafts).
		AddRing(60.0f, 4, 45.0f);
		AddRing(25.0f, 8, 0.0f);
	}

	float ComputeVisibility01(const TArray<FProbeRay>& Rays, const TArray<bool>& Occluded)
	{
		float TotalWeight = 0.0f;
		float VisibleWeight = 0.0f;
		for (int32 i = 0; i < Rays.Num(); ++i)
		{
			const float W = FMath::Max(Rays[i].Weight, 0.0f);
			TotalWeight += W;
			if (!Occluded.IsValidIndex(i) || !Occluded[i])
			{
				VisibleWeight += W;
			}
		}
		if (TotalWeight <= 1.0e-6f)
		{
			return 1.0f;
		}
		return FMath::Clamp(VisibleWeight / TotalWeight, 0.0f, 1.0f);
	}

	float ComputeSkyFactor(float Visibility01, float MinSky, float VisLow, float VisHigh)
	{
		const float MinF = FMath::Clamp(MinSky, 0.0f, 1.0f);
		const float Lo = FMath::Clamp(VisLow, 0.0f, 1.0f);
		const float Hi = FMath::Clamp(VisHigh, Lo + 1.0e-4f, 1.0f);
		const float V = FMath::Clamp(Visibility01, 0.0f, 1.0f);
		if (V <= Lo)
		{
			return MinF;
		}
		if (V >= Hi)
		{
			return 1.0f;
		}
		const float T = (V - Lo) / (Hi - Lo);
		const float S = FMath::SmoothStep(0.0f, 1.0f, T);
		return FMath::Clamp(MinF + (1.0f - MinF) * S, MinF, 1.0f);
	}

	float ComputeEnclosure01(float SkyFactor, float MinSky)
	{
		const float MinF = FMath::Clamp(MinSky, 0.0f, 0.98f);
		if (MinF >= 0.98f)
		{
			return 0.0f;
		}
		const float F = FMath::Clamp(SkyFactor, 0.0f, 1.0f);
		return FMath::Clamp((1.0f - F) / (1.0f - MinF), 0.0f, 1.0f);
	}

	float ComputeExposureMaxEV(float BaseMaxEV, float BaseMinEV, float Enclosure01, float ExposureCapEV)
	{
		if (ExposureCapEV <= 0.0f)
		{
			return BaseMaxEV;
		}
		// Never collapse the auto-exposure range below half a stop.
		const float FloorEV = BaseMinEV + 0.5f;
		const float CappedEV = FMath::Max(FMath::Min(BaseMaxEV, ExposureCapEV), FloorEV);
		const float Enclosure = FMath::Clamp(Enclosure01, 0.0f, 1.0f);
		return FMath::Max(FMath::Lerp(BaseMaxEV, CappedEV, Enclosure), FloorEV);
	}

	float SmoothFactor(float Current, float Target, float DeltaSeconds, float TauSeconds)
	{
		if (DeltaSeconds <= 0.0f)
		{
			return Current; // no time elapsed: no-op
		}
		if (TauSeconds <= 1.0e-4f)
		{
			return Target;
		}
		// Clamp the frame step so a load hitch cannot pop the ambient; a 0.25 s step already reaches ~50 % at the
		// default 0.35 s time constant and the remaining gap is closed over the next frames.
		const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.25f);
		const float Alpha = 1.0f - FMath::Exp(-Dt / TauSeconds);
		const float Out = Current + (Target - Current) * Alpha;
		// Guard against floating-point overshoot past the target.
		return (Target >= Current) ? FMath::Min(Out, Target) : FMath::Max(Out, Target);
	}

	float QuantizeFactor(float Factor, float Step)
	{
		// Bucket grid 1 / N with N = round(1 / Step) (Step 0.005 -> N = 200 buckets) so the 0 and 1 end points are
		// EXACT: 1.0 (open sky) must stay bit-exact 1.0f and never turn into 0.99999998 and trigger a push.
		const double S = FMath::Max(static_cast<double>(Step), 1.0e-5);
		const double F = FMath::Clamp(static_cast<double>(Factor), 0.0, 1.0);
		const int32 Buckets = FMath::Max(FMath::RoundToInt(1.0 / S), 1);
		const int32 Idx = FMath::Clamp(FMath::RoundToInt(F * static_cast<double>(Buckets)), 0, Buckets);
		if (Idx <= 0)
		{
			return 0.0f;
		}
		if (Idx >= Buckets)
		{
			return 1.0f;
		}
		return static_cast<float>(static_cast<double>(Idx) / static_cast<double>(Buckets));
	}

	bool IsSkyTransparentBlock(FName DefId)
	{
		if (DefId.IsNone())
		{
			return false;
		}
		// Glass family (greenhouse roof / windows) lets sky light through. Checked by id substring so it works no matter
		// how many glass variants exist in the block registry.
		const FString Name = DefId.ToString().ToLower();
		return Name.Contains(TEXT("glass"));
	}

	bool ClipRaySlabLocal(const FVector& Origin, const FVector& Dir, const FVector& Min, const FVector& Max, double& InOutTMin, double& InOutTMax)
	{
		double TMin = FMath::Max(static_cast<double>(InOutTMin), 0.0);
		double TMax = static_cast<double>(InOutTMax);
		if (TMax < TMin)
		{
			return false;
		}
		auto ClipAxis = [&TMin, &TMax](double O, double D, double Lo, double Hi) -> bool
		{
			if (FMath::Abs(D) < ProbeSlabEps)
			{
				return O >= Lo && O <= Hi;
			}
			double T1 = (Lo - O) / D;
			double T2 = (Hi - O) / D;
			if (T1 > T2)
			{
				Swap(T1, T2);
			}
			TMin = FMath::Max(TMin, T1);
			TMax = FMath::Min(TMax, T2);
			return TMin <= TMax;
		};
		if (!ClipAxis(Origin.X, Dir.X, Min.X, Max.X) || !ClipAxis(Origin.Y, Dir.Y, Min.Y, Max.Y) || !ClipAxis(Origin.Z, Dir.Z, Min.Z, Max.Z))
		{
			return false;
		}
		InOutTMin = TMin;
		InOutTMax = TMax;
		return true;
	}

	bool WalkCellsRay(const FVector& LocalOriginCm, const FVector& LocalDir, double TMin, double TMax, float CellCm,
		const TFunctionRef<bool(const FIntVector&)>& CellOpaque, double& OutT)
	{
		OutT = TMax;
		if (CellCm <= 0.0f || TMax < TMin)
		{
			return false;
		}
		// Any component with |Dir| ~ 0 is treated as never crossing a cell boundary on that axis.
		const double D[3] = { LocalDir.X, LocalDir.Y, LocalDir.Z };
		const double O[3] = { LocalOriginCm.X, LocalOriginCm.Y, LocalOriginCm.Z };
		const double Cell = static_cast<double>(CellCm);

		const FVector Entry = LocalOriginCm + LocalDir * TMin;
		int32 C[3] = { FMath::FloorToInt(Entry.X / Cell), FMath::FloorToInt(Entry.Y / Cell), FMath::FloorToInt(Entry.Z / Cell) };
		if (CellOpaque(FIntVector(C[0], C[1], C[2])))
		{
			OutT = TMin;
			return true;
		}

		int32 Step[3] = { 0, 0, 0 };
		double TNext[3] = { 1.0e30, 1.0e30, 1.0e30 };
		double TDelta[3] = { 1.0e30, 1.0e30, 1.0e30 };
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (FMath::Abs(D[Axis]) < ProbeSlabEps)
			{
				continue;
			}
			Step[Axis] = D[Axis] > 0.0 ? 1 : -1;
			const double BoundaryCm = (D[Axis] > 0.0 ? static_cast<double>(C[Axis] + 1) : static_cast<double>(C[Axis])) * Cell;
			TNext[Axis] = (BoundaryCm - O[Axis]) / D[Axis];
			TDelta[Axis] = Cell / FMath::Abs(D[Axis]);
		}

		const int32 MaxIter = FMath::Clamp(FMath::CeilToInt((TMax - TMin) / Cell) + 4, 1, 8192);
		for (int32 Iter = 0; Iter < MaxIter; ++Iter)
		{
			// Advance along the axis whose next cell boundary is nearest.
			int32 Axis = 0;
			if (TNext[1] < TNext[Axis]) { Axis = 1; }
			if (TNext[2] < TNext[Axis]) { Axis = 2; }
			if (Step[Axis] == 0 || TNext[Axis] > TMax)
			{
				break;
			}
			OutT = FMath::Max(TNext[Axis], TMin);
			C[Axis] += Step[Axis];
			TNext[Axis] += TDelta[Axis];
			if (CellOpaque(FIntVector(C[0], C[1], C[2])))
			{
				return true;
			}
		}
		return false;
	}

	bool ComputeStructureLocalBounds(const FExoStructure& S, FVector& OutMinCm, FVector& OutMaxCm)
	{
		if (S.CellToBlock.Num() == 0)
		{
			return false;
		}
		int32 MinC[3] = { MAX_int32, MAX_int32, MAX_int32 };
		int32 MaxC[3] = { MIN_int32, MIN_int32, MIN_int32 };
		bool bAny = false;
		for (const TPair<FIntVector, int32>& Pair : S.CellToBlock)
		{
			if (!S.Blocks.IsValidIndex(Pair.Value))
			{
				continue; // stale occupancy entry
			}
			MinC[0] = FMath::Min(MinC[0], Pair.Key.X); MaxC[0] = FMath::Max(MaxC[0], Pair.Key.X);
			MinC[1] = FMath::Min(MinC[1], Pair.Key.Y); MaxC[1] = FMath::Max(MaxC[1], Pair.Key.Y);
			MinC[2] = FMath::Min(MinC[2], Pair.Key.Z); MaxC[2] = FMath::Max(MaxC[2], Pair.Key.Z);
			bAny = true;
		}
		if (!bAny)
		{
			return false;
		}
		const double Cell = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		OutMinCm = FVector(MinC[0] * Cell, MinC[1] * Cell, MinC[2] * Cell);
		OutMaxCm = FVector((MaxC[0] + 1) * Cell, (MaxC[1] + 1) * Cell, (MaxC[2] + 1) * Cell);
		return true;
	}

	bool ProbeStructureOccludedWithBounds(const FExoStructure& S, const FVector& LocalMinCm, const FVector& LocalMaxCm, float CellCm,
		const FVector& WorldOriginCm, const FVector& WorldDir, double MaxDistCm, double& OutT)
	{
		OutT = MaxDistCm;
		if (MaxDistCm <= 0.0 || CellCm <= 0.0f || S.Blocks.Num() == 0)
		{
			return false;
		}
		FVector LocalDir = S.Rotation.UnrotateVector(WorldDir);
		const double DirLen = LocalDir.Size();
		if (DirLen < 1.0e-6)
		{
			return false;
		}
		LocalDir /= DirLen; // quaternion rotation preserves length; normalise defensively
		const FVector LocalO = S.Rotation.UnrotateVector(WorldOriginCm - S.OriginCm);

		double TMin = 0.0;
		double TMax = MaxDistCm;
		if (!ClipRaySlabLocal(LocalO, LocalDir, LocalMinCm, LocalMaxCm, TMin, TMax))
		{
			return false;
		}

		const FExoStructure* SConst = &S;
		auto CellOpaque = [SConst](const FIntVector& Cell) -> bool
		{
			const int32* BlockIdx = SConst->CellToBlock.Find(Cell);
			if (!BlockIdx || !SConst->Blocks.IsValidIndex(*BlockIdx))
			{
				return false;
			}
			return !IsSkyTransparentBlock(SConst->Blocks[*BlockIdx].DefId);
		};

		double HitT = TMax;
		if (WalkCellsRay(LocalO, LocalDir, TMin, TMax, CellCm, CellOpaque, HitT))
		{
			OutT = HitT;
			return true;
		}
		return false;
	}

	bool ProbeStructureOccluded(const FExoStructure& S, const FVector& WorldOriginCm, const FVector& WorldDir, double MaxDistCm, double& OutT)
	{
		OutT = MaxDistCm;
		FVector LocalMin, LocalMax;
		if (!ComputeStructureLocalBounds(S, LocalMin, LocalMax))
		{
			return false;
		}
		return ProbeStructureOccludedWithBounds(S, LocalMin, LocalMax, ExoGrid::CellCm(S.GridKind), WorldOriginCm, WorldDir, MaxDistCm, OutT);
	}

	// ============================================================================
	// World probe
	// ============================================================================
	float ProbeSkyVisibility(UWorld* World, const FVector& ViewLocationCm, float RayLengthCm, float MinStepCm, float MaxStepCm,
		int32* OutOccludedRays, int32* OutTotalRays)
	{
		TArray<FProbeRay> Rays;
		BuildProbeRays(Rays);
		TArray<bool> Occluded;
		Occluded.Init(false, Rays.Num());
		if (OutOccludedRays) { *OutOccludedRays = 0; }
		if (OutTotalRays) { *OutTotalRays = Rays.Num(); }
		if (!World || ViewLocationCm.ContainsNaN())
		{
			return 1.0f;
		}

		const float Len = FMath::Clamp(RayLengthCm, 100.0f, 20000.0f);
		const float MinStep = FMath::Clamp(MinStepCm, 5.0f, 200.0f);
		const float MaxStep = FMath::Clamp(MaxStepCm, MinStep, 1000.0f);

		// Terrain: loaded voxel chunk SDFs (edits / caves included). Chunks that are not loaded count as open air.
		const UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
		const bool bHasChunks = Chunks != nullptr && Chunks->IsWorldInitialized();

		// Structures: gather local bounds once per probe, skipping structures outside the probe sphere.
		struct FCachedStructure
		{
			const FExoStructure* S = nullptr;
			FVector LocalMin = FVector::ZeroVector;
			FVector LocalMax = FVector::ZeroVector;
			float CellCm = 100.0f;
		};
		TArray<FCachedStructure, TInlineAllocator<8>> Structures;
		if (const UExoConstructionSubsystem* Construction = World->GetSubsystem<UExoConstructionSubsystem>())
		{
			for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Construction->GetStructures())
			{
				const FExoStructure* S = Pair.Value.Get();
				if (!S || S->Blocks.Num() == 0 || S->CellToBlock.Num() == 0)
				{
					continue;
				}
				FCachedStructure Cached;
				if (!ComputeStructureLocalBounds(*S, Cached.LocalMin, Cached.LocalMax))
				{
					continue;
				}
				const FVector CenterWorld = S->OriginCm + S->Rotation.RotateVector((Cached.LocalMin + Cached.LocalMax) * 0.5);
				const double HalfDiag = (Cached.LocalMax - Cached.LocalMin).Size() * 0.5;
				const double Reach = static_cast<double>(Len) + HalfDiag;
				if (FVector::DistSquared(CenterWorld, ViewLocationCm) > Reach * Reach)
				{
					continue;
				}
				Cached.S = S;
				Cached.CellCm = ExoGrid::CellCm(S->GridKind);
				Structures.Add(Cached);
			}
		}

		int32 OccludedCount = 0;
		for (int32 RayIdx = 0; RayIdx < Rays.Num(); ++RayIdx)
		{
			const FVector& Dir = Rays[RayIdx].Dir;
			bool bOcc = false;

			if (bHasChunks)
			{
				// Adaptive sphere-trace-like march: advance by half the SDF clearance (clamped) so thin roofs are not
				// jumped over; the 0.5 factor covers trilinear interpolation error of the coarse 1 m voxel grid.
				float T = MinStep;
				int32 Guard = 0;
				while (T <= Len && Guard++ < 4096)
				{
					const FVector P = ViewLocationCm + Dir * T;
					float SdfCm = 0.0f;
					if (Chunks->SampleLoadedSdfCm(P, SdfCm))
					{
						if (SdfCm < 0.0f)
						{
							bOcc = true;
							break;
						}
						T += FMath::Clamp(SdfCm * 0.5f, MinStep, MaxStep);
					}
					else
					{
						T += MaxStep;
					}
				}
			}

			if (!bOcc && Structures.Num() > 0)
			{
				for (const FCachedStructure& Cached : Structures)
				{
					double HitT = 0.0;
					if (ProbeStructureOccludedWithBounds(*Cached.S, Cached.LocalMin, Cached.LocalMax, Cached.CellCm, ViewLocationCm, Dir, static_cast<double>(Len), HitT))
					{
						bOcc = true;
						break;
					}
				}
			}

			Occluded[RayIdx] = bOcc;
			if (bOcc)
			{
				++OccludedCount;
			}
		}

		if (OutOccludedRays) { *OutOccludedRays = OccludedCount; }
		return ComputeVisibility01(Rays, Occluded);
	}

	// ============================================================================
	// Self-tests (pure helpers + synthetic structures; no world)
	// ============================================================================
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		int32 Passed = 0;
		int32 Failed = 0;
		auto Check = [&OutPass, &OutFail, &Passed, &Failed](bool bCond, const FString& Label)
		{
			if (bCond)
			{
				++Passed;
				OutPass.Add(Label);
			}
			else
			{
				++Failed;
				OutFail.Add(Label);
			}
		};

		TArray<FProbeRay> Rays;
		BuildProbeRays(Rays);

		// ---- 1) ray fan: count, unit length, upward, cosine weights, balanced azimuths
		{
			bool bOk = Rays.Num() == NumProbeRays && Rays.Num() == 13;
			double WeightSum = 0.0;
			double LateralSum = 0.0;
			for (const FProbeRay& Ray : Rays)
			{
				const double L = Ray.Dir.Size();
				bOk &= FMath::Abs(L - 1.0) < 1.0e-5;
				bOk &= Ray.Dir.Z > 0.30f;
				// Cosine weighting: weight == sin(elevation) == Dir.Z.
				bOk &= FMath::Abs(Ray.Weight - Ray.Dir.Z) < 1.0e-5f;
				bOk &= Ray.Weight > 0.0f;
				WeightSum += Ray.Weight;
				LateralSum += FVector2D(Ray.Dir.X, Ray.Dir.Y).Size();
			}
			// Lateral components cancel over symmetric rings: sum of XY dirs ~ 0.
			double XYx = 0.0, XYy = 0.0;
			for (const FProbeRay& Ray : Rays) { XYx += Ray.Dir.X; XYy += Ray.Dir.Y; }
			bOk &= FMath::Abs(XYx) < 1.0e-4 && FMath::Abs(XYy) < 1.0e-4;
			bOk &= LateralSum > 0.0; // ring rays are tilted, not all vertical
			// 1 + 4*sin(60) + 8*sin(25) = 7.8453...
			bOk &= FMath::Abs(WeightSum - 7.8453) < 2.0e-3;
			Check(bOk, FString::Printf(TEXT("Interior: probe ray fan = %d unit upward rays, cosine weights (sum %.4f, lateral balance ok)"), Rays.Num(), WeightSum));
		}

		// ---- 2) open sky -> visibility 1 -> sky factor exactly 1
		{
			TArray<bool> None;
			None.Init(false, Rays.Num());
			const float Vis = ComputeVisibility01(Rays, None);
			const float Factor = ComputeSkyFactor(Vis, 0.08f);
			Check(FMath::IsNearlyEqual(Vis, 1.0f, 1.0e-5f) && Factor == 1.0f,
				FString::Printf(TEXT("Interior: open sky visibility %.3f -> sky factor %.3f (exactly 1, outdoor look untouched)"), Vis, Factor));
		}

		// ---- 3) fully enclosed -> visibility 0 -> factor == min sky
		{
			TArray<bool> All;
			All.Init(true, Rays.Num());
			const float Vis = ComputeVisibility01(Rays, All);
			const float Factor = ComputeSkyFactor(Vis, 0.08f);
			Check(Vis == 0.0f && FMath::IsNearlyEqual(Factor, 0.08f, 1.0e-5f) && Factor <= 0.08f + 1.0e-4f,
				FString::Printf(TEXT("Interior: fully enclosed visibility %.3f -> sky factor %.3f == min sky 0.08"), Vis, Factor));
		}

		// ---- 4) partial occlusion: monotonic, between bounds, weighted (zenith ray outweighs a low-ring ray)
		{
			TArray<bool> Occ;
			Occ.Init(false, Rays.Num());
			// Ray order: 0 = zenith, 1..4 = 60 deg ring, 5..12 = 25 deg ring.
			Occ[0] = true; // only zenith blocked (small parasol directly overhead)
			const float VisZenith = ComputeVisibility01(Rays, Occ);
			const float FacZenith = ComputeSkyFactor(VisZenith, 0.08f);
			Occ.Init(false, Rays.Num());
			Occ[5] = true; // only one low-ring ray blocked
			const float VisLow = ComputeVisibility01(Rays, Occ);
			// Roof directly overhead + upper ring blocked, lower ring open (3x3 overhang / veranda).
			Occ.Init(false, Rays.Num());
			Occ[0] = true; Occ[1] = true; Occ[2] = true; Occ[3] = true; Occ[4] = true;
			const float VisRoof = ComputeVisibility01(Rays, Occ);
			const float FacRoof = ComputeSkyFactor(VisRoof, 0.08f);
			// Everything blocked except half of the lower ring (room with a large opening on one side).
			Occ.Init(false, Rays.Num());
			for (int32 i = 0; i < 9; ++i) { Occ[i] = true; }
			const float VisRoom = ComputeVisibility01(Rays, Occ);
			const float FacRoom = ComputeSkyFactor(VisRoom, 0.08f);

			// Smoothstep expectation for the veranda: vis = 8*sin(25)/7.8453 = 0.4309 -> t = (0.4309-0.05)/0.6.
			const float T = (VisRoof - 0.05f) / 0.60f;
			const float ExpectedRoof = 0.08f + 0.92f * FMath::SmoothStep(0.0f, 1.0f, T);
			bool bOk = VisZenith < 1.0f && VisZenith > 0.85f;                 // blocking the zenith drops weighted visibility ~0.127
			bOk &= VisZenith < VisLow;                                        // zenith ray is weighted more than a low-ring ray
			bOk &= VisLow < 0.99f;
			bOk &= FacZenith == 1.0f;                                         // a single overhead obstacle does not dim (no pop under small eaves)
			bOk &= VisRoom < VisRoof && VisRoof < VisZenith && VisRoom > 0.0f; // side-open room is more enclosed than the veranda
			bOk &= FacRoof > 0.08f && FacRoof < 1.0f && FacRoom > 0.08f && FacRoom < 1.0f;
			bOk &= FacRoom < FacRoof;                                         // more enclosure -> darker
			bOk &= FMath::Abs(FacRoof - ExpectedRoof) < 2.0e-3f;
			// Monotonic sweep: walking visibility 0 -> 1 never decreases the factor.
			float Prev = -1.0f;
			for (int32 Step = 0; Step <= 100; ++Step)
			{
				const float F = ComputeSkyFactor(static_cast<float>(Step) / 100.0f, 0.08f);
				bOk &= F >= Prev - 1.0e-6f && F >= 0.08f - 1.0e-6f && F <= 1.0f + 1.0e-6f;
				Prev = F;
			}
			Check(bOk, FString::Printf(TEXT("Interior: partial occlusion monotonic (zenith-only vis %.3f fac %.2f | roof vis %.3f fac %.3f | side-open room vis %.3f fac %.3f)"), VisZenith, FacZenith, VisRoof, FacRoof, VisRoom, FacRoom));
		}

		// ---- 5) smoothing: converges, no overshoot, frame-rate independent
		{
			float F = 1.0f;
			bool bOk = true;
			float MaxStep = 0.0f;
			const float Dt = 1.0f / 60.0f;
			const float Tau = 0.35f;
			const float ExpectedFirst = 1.0f - (1.0f - 0.08f) * (1.0f - FMath::Exp(-Dt / Tau));
			for (int32 i = 0; i < 600; ++i)
			{
				const float Prev = F;
				F = SmoothFactor(F, 0.08f, Dt, Tau);
				bOk &= F <= Prev + 1.0e-7f && F >= 0.08f - 1.0e-6f;
				if (i == 0) { bOk &= FMath::Abs(F - ExpectedFirst) < 1.0e-4f; }
				MaxStep = FMath::Max(MaxStep, Prev - F);
			}
			bOk &= FMath::Abs(F - 0.08f) < 1.0e-3f; // converged after 10 s (28 tau)
			// Upward direction: never overshoots 1.0; huge dt lands exactly on the target; zero dt is a no-op.
			float Up = 0.08f;
			for (int32 i = 0; i < 600; ++i)
			{
				Up = SmoothFactor(Up, 1.0f, Dt, Tau);
				bOk &= Up <= 1.0f + 1.0e-7f && Up >= 0.08f - 1.0e-7f;
			}
			bOk &= FMath::Abs(Up - 1.0f) < 1.0e-3f;
			bOk &= SmoothFactor(0.4f, 0.9f, 0.0f, Tau) == 0.4f; // dt = 0 is a no-op
			// Long hitch: the frame step is clamped to 0.25 s, so the factor takes a partial step (never jumps) and the
			// following frames converge normally.
			const float HugeDt = SmoothFactor(0.4f, 0.9f, 10.0f, Tau);
			bOk &= FMath::Abs(HugeDt - SmoothFactor(0.4f, 0.9f, 0.25f, Tau)) < 1.0e-6f;
			bOk &= HugeDt > 0.4f && HugeDt < 0.9f;
			bOk &= MaxStep < 0.05f; // at 60 fps the first frame moves ~4.5 % of the range (no pop)
			Check(bOk, FString::Printf(TEXT("Interior: smoothing 1.0 -> 0.08 converges to %.4f without overshoot (max per-frame step %.4f, 60 fps, tau %.2f s)"), F, MaxStep, Tau));
		}

		// ---- 6) quantisation: step 0.005, idempotent, clamped
		{
			bool bOk = FMath::Abs(QuantizeFactor(0.0834f, 0.005f) - 0.085f) < 1.0e-5f;
			bOk &= QuantizeFactor(1.0f, 0.005f) == 1.0f;
			bOk &= QuantizeFactor(0.0f, 0.005f) == 0.0f;
			bOk &= QuantizeFactor(1.3f, 0.005f) == 1.0f;
			bOk &= QuantizeFactor(-0.2f, 0.005f) == 0.0f;
			for (int32 i = 0; i <= 1000; ++i)
			{
				const float X = static_cast<float>(i) / 1000.0f;
				const float Q = QuantizeFactor(X, 0.005f);
				bOk &= FMath::Abs(Q - X) <= 0.0025f + 1.0e-5f;
				bOk &= FMath::Abs(QuantizeFactor(Q, 0.005f) - Q) < 1.0e-6f;
			}
			// Inside the [0.4975..0.5025) bucket the quantised value is identical (no render-state push).
			bOk &= QuantizeFactor(0.500f, 0.005f) == QuantizeFactor(0.502f, 0.005f);
			bOk &= QuantizeFactor(0.500f, 0.005f) != QuantizeFactor(0.506f, 0.005f);
			bOk &= QuantizeFactor(0.998f, 0.005f) == 1.0f; // near-open sky snaps to the exact open-sky value
			bOk &= QuantizeFactor(0.08f, 0.005f) == 0.08f;
			Check(bOk, TEXT("Interior: factor quantisation 0.005 is idempotent, clamped and suppresses sub-step pushes"));
		}

		// ---- 7) exposure cap: day max EV capped while enclosed, night band unchanged, disabled = no change
		{
			const float MinSky = 0.08f;
			const float EncOpen = ComputeEnclosure01(1.0f, MinSky);
			const float EncDeep = ComputeEnclosure01(MinSky, MinSky);
			const float EncHalf = ComputeEnclosure01(0.54f, MinSky); // (1 - 0.54) / (1 - 0.08) = 0.5
			const float DayOpen = ComputeExposureMaxEV(15.5f, 8.5f, EncOpen, 13.2f);
			const float DayDeep = ComputeExposureMaxEV(15.5f, 8.5f, EncDeep, 13.2f);
			const float DayHalf = ComputeExposureMaxEV(15.5f, 8.5f, EncHalf, 13.2f);
			const float Night = ComputeExposureMaxEV(10.2f, 9.6f, EncDeep, 13.2f);
			const float Off = ComputeExposureMaxEV(15.5f, 8.5f, EncDeep, 0.0f);
			const float FloorCase = ComputeExposureMaxEV(15.5f, 8.5f, EncDeep, 5.0f);
			bool bOk = EncOpen == 0.0f && EncDeep == 1.0f && FMath::Abs(EncHalf - 0.5f) < 1.0e-5f;
			bOk &= ComputeEnclosure01(0.0f, MinSky) == 1.0f && ComputeEnclosure01(0.5f, 0.5f) == 1.0f;
			bOk &= DayOpen == 15.5f;
			bOk &= FMath::IsNearlyEqual(DayDeep, 13.2f, 1.0e-5f);
			bOk &= FMath::IsNearlyEqual(DayHalf, 14.35f, 1.0e-4f);
			bOk &= Night == 10.2f;
			bOk &= Off == 15.5f;
			bOk &= FMath::IsNearlyEqual(FloorCase, 9.0f, 1.0e-5f); // never below BaseMinEV + 0.5
			Check(bOk, FString::Printf(TEXT("Interior: exposure cap day %.2f -> %.2f EV when enclosed (half %.2f), night %.2f unchanged, disabled %.2f, floor case %.2f"), DayOpen, DayDeep, DayHalf, Night, Off, FloorCase));
		}

		// ---- 8) synthetic 3x3 roof slab: block + DDA tests
		auto MakeStructure = [](int32 GridKind, FName DefId, const TArray<FIntVector>& Cells, const FVector& Origin, const FQuat& Rot) -> TSharedPtr<FExoStructure>
		{
			TSharedPtr<FExoStructure> S = MakeShared<FExoStructure>();
			S->Id = 1;
			S->GridKind = static_cast<uint8>(GridKind);
			S->OriginCm = Origin;
			S->Rotation = Rot;
			FExoBlockInstance Block;
			Block.Index = 0;
			Block.DefId = DefId;
			Block.Cell = Cells.Num() > 0 ? Cells[0] : FIntVector::ZeroValue;
			Block.Progress = 100;
			S->Blocks.Add(Block);
			for (const FIntVector& C : Cells)
			{
				S->CellToBlock.Add(C, 0);
			}
			return S;
		};
		auto MakeGrid = [](int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1)
		{
			TArray<FIntVector> Cells;
			for (int32 X = X0; X <= X1; ++X)
				for (int32 Y = Y0; Y <= Y1; ++Y)
					for (int32 Z = Z0; Z <= Z1; ++Z)
						Cells.Add(FIntVector(X, Y, Z));
			return Cells;
		};

		{
			const TSharedPtr<FExoStructure> Roof = MakeStructure(0, FName(TEXT("stone_block")), MakeGrid(0, 2, 0, 2, 2, 2), FVector::ZeroVector, FQuat::Identity);
			FVector LocalMin, LocalMax;
			const bool bBounds = ComputeStructureLocalBounds(*Roof, LocalMin, LocalMax);
			const bool bBoundsOk = bBounds && LocalMin.Equals(FVector(0, 0, 200), 0.01) && LocalMax.Equals(FVector(300, 300, 300), 0.01);

			double T = 0.0;
			// From under the roof (150,150,150) straight up: enters the slab at z = 200 -> t = 50 cm.
			const bool bUp = ProbeStructureOccluded(*Roof, FVector(150, 150, 150), FVector::UpVector, 500.0, T);
			const double TUp = T;
			const bool bUpOk = bUp && FMath::Abs(TUp - 50.0) < 1.0e-3;
			// Downward / horizontal under the slab: no block.
			const bool bDown = ProbeStructureOccluded(*Roof, FVector(150, 150, 150), FVector(0, 0, -1), 500.0, T);
			const bool bHoriz = ProbeStructureOccluded(*Roof, FVector(150, 150, 150), FVector(1, 0, 0), 500.0, T);
			// Too short a ray (stops 10 cm below the slab): not occluded.
			const bool bShort = ProbeStructureOccluded(*Roof, FVector(150, 150, 150), FVector::UpVector, 40.0, T);
			// From inside the slab: immediate hit at t = 0.
			double TIn = -1.0;
			const bool bInside = ProbeStructureOccluded(*Roof, FVector(150, 150, 250), FVector::UpVector, 500.0, TIn);
			// Horizontal from outside the slab edge at slab height: enters at x = 0 -> t = 100 cm.
			double TSide = 0.0;
			const bool bSide = ProbeStructureOccluded(*Roof, FVector(-100, 150, 250), FVector(1, 0, 0), 500.0, TSide);
			// Diagonal 45 deg from below: reaches z = 200 at t = 50 * sqrt(2) = 70.7107 cm.
			double TDiag = 0.0;
			const bool bDiag = ProbeStructureOccluded(*Roof, FVector(150, 150, 150), FVector(1, 0, 1).GetSafeNormal(), 500.0, TDiag);
			// Far below: enters at t = 700.
			double TFell = 0.0;
			const bool bFar = ProbeStructureOccluded(*Roof, FVector(150, 150, -500), FVector::UpVector, 1000.0, TFell);
			// Ray starting above the slab going up: never hits.
			const bool bAbove = ProbeStructureOccluded(*Roof, FVector(150, 150, 400), FVector::UpVector, 500.0, T);

			bool bOk = bBoundsOk && bUpOk && !bDown && !bHoriz && !bShort && !bAbove;
			bOk &= bInside && TIn <= 1.0e-3;
			bOk &= bSide && FMath::Abs(TSide - 100.0) < 1.0e-3;
			bOk &= bDiag && FMath::Abs(TDiag - 50.0 * FMath::Sqrt(2.0)) < 1.0e-2;
			bOk &= bFar && FMath::Abs(TFell - 700.0) < 1.0e-3;
			Check(bOk, FString::Printf(TEXT("Interior: 3x3 roof slab DDA: up hit t=%.1f, side t=%.1f, diagonal t=%.2f, far t=%.1f; down/horiz/short/above clear"), bUp ? TUp : -1.0, TSide, TDiag, TFell));
		}

		// ---- 9) rotated structure (yaw 90 deg) + small-grid (25 cm cells) structure
		{
			const FQuat Yaw90(FVector::UpVector, UE_HALF_PI);
			const TSharedPtr<FExoStructure> Rot = MakeStructure(0, FName(TEXT("wood_block")), MakeGrid(0, 0, 0, 0, 2, 2), FVector(1000, 0, 0), Yaw90);
			// Cell (0,0,2..) local bounds [0..100, 0..100, 200..300] -> world x in [900..1000], y in [0..100], z in [200..300].
			double T = 0.0;
			const bool bHit = ProbeStructureOccluded(*Rot, FVector(950, 50, 100), FVector::UpVector, 500.0, T);
			const double THitRot = T;
			const bool bHitOk = bHit && FMath::Abs(THitRot - 100.0) < 1.0e-2;
			const bool bMirror = ProbeStructureOccluded(*Rot, FVector(1050, 50, 100), FVector::UpVector, 500.0, T);
			const bool bWrongSide = ProbeStructureOccluded(*Rot, FVector(950, -50, 100), FVector::UpVector, 500.0, T);

			// Small grid: 8x8x1 cells (2 m x 2 m x 0.25 m) at z cells 8..8 => [200..225] cm.
			const TSharedPtr<FExoStructure> Thin = MakeStructure(1, FName(TEXT("wood_floor")), MakeGrid(0, 7, 0, 7, 8, 8), FVector::ZeroVector, FQuat::Identity);
			double TThin = 0.0;
			const bool bThinHit = ProbeStructureOccluded(*Thin, FVector(100, 100, 100), FVector::UpVector, 500.0, TThin);
			const bool bThinOk = bThinHit && FMath::Abs(TThin - 100.0) < 1.0e-2;
			Check(bHitOk && !bMirror && !bWrongSide && bThinOk,
				FString::Printf(TEXT("Interior: rotated (yaw 90) structure hit t=%.1f, mirrored side clear; small-grid 25 cm floor hit t=%.1f"), bHit ? THitRot : -1.0, TThin));
		}

		// ---- 10) glass blocks are sky-transparent; solid blocks are not; stale occupancy entries ignored
		{
			const TSharedPtr<FExoStructure> Glass = MakeStructure(0, FName(TEXT("glass_block")), MakeGrid(0, 1, 0, 1, 2, 2), FVector::ZeroVector, FQuat::Identity);
			double T = 0.0;
			const bool bGlassHit = ProbeStructureOccluded(*Glass, FVector(50, 50, 100), FVector::UpVector, 500.0, T);
			const TSharedPtr<FExoStructure> Solid = MakeStructure(0, FName(TEXT("stone_block")), MakeGrid(0, 1, 0, 1, 2, 2), FVector::ZeroVector, FQuat::Identity);
			const bool bSolidHit = ProbeStructureOccluded(*Solid, FVector(50, 50, 100), FVector::UpVector, 500.0, T);

			const TSharedPtr<FExoStructure> Stale = MakeStructure(0, FName(TEXT("stone_block")), MakeGrid(0, 0, 0, 0, 2, 2), FVector::ZeroVector, FQuat::Identity);
			Stale->CellToBlock.Add(FIntVector(1, 0, 2), 77); // invalid block index
			const bool bStaleHit = ProbeStructureOccluded(*Stale, FVector(150, 50, 100), FVector::UpVector, 500.0, T);

			bool bOk = !bGlassHit && bSolidHit && !bStaleHit;
			bOk &= IsSkyTransparentBlock(FName(TEXT("glass_block")));
			bOk &= IsSkyTransparentBlock(FName(TEXT("glass")));
			bOk &= IsSkyTransparentBlock(FName(TEXT("Glass_Pane_Half")));
			bOk &= !IsSkyTransparentBlock(FName(TEXT("stone_block")));
			bOk &= !IsSkyTransparentBlock(FName(TEXT("wood_wall")));
			bOk &= !IsSkyTransparentBlock(NAME_None);
			Check(bOk, TEXT("Interior: glass roof passes sky rays, solid block occludes, stale occupancy entries ignored"));
		}

		// ---- 11) slab clip edges: miss, parallel outside, origin inside, zero-length range
		{
			double T0 = 0.0, T1 = 100.0;
			const bool bHit = ClipRaySlabLocal(FVector(50, 50, -50), FVector(0, 0, 1), FVector(0, 0, 0), FVector(100, 100, 100), T0, T1);
			const bool bInside = ClipRaySlabLocal(FVector(50, 50, 50), FVector(0, 0, 1), FVector(0, 0, 0), FVector(100, 100, 100), T0, T1);
			double M0 = 0.0, M1 = 100.0;
			const bool bMiss = ClipRaySlabLocal(FVector(150, 50, -50), FVector(0, 0, 1), FVector(0, 0, 0), FVector(100, 100, 100), M0, M1);
			double P0 = 0.0, P1 = 100.0;
			const bool bParallelOutside = ClipRaySlabLocal(FVector(-50, 50, 50), FVector(0, 0, 1), FVector(0, 0, 0), FVector(100, 100, 100), P0, P1);
			double Z0 = 0.0, Z1 = 40.0;
			const bool bTooShort = ClipRaySlabLocal(FVector(50, 50, -50), FVector(0, 0, 1), FVector(0, 0, 0), FVector(100, 100, 100), Z0, Z1);
			Check(bHit && bInside && !bMiss && !bParallelOutside && !bTooShort,
				TEXT("Interior: ray-slab clip (hit, origin inside, miss, parallel outside, distance too short)"));
		}

		// Keep the counters referenced (mirrors the ExoSky suite layout: labels only go into OutPass / OutFail).
		(void)Passed;
		(void)Failed;
	}
}
