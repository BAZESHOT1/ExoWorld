// ExoWorld Stage 5 — electrical power network simulation (pure logic on FExoStructure; server authoritative).
// Owned by Agent POWER. Deterministic, allocation-light, O(cells) rebuild / O(blocks) tick.
//
// Model summary
// -------------
//  * Components: connected components of COMPLETE (Progress >= 100) conducting (Def.bConductive) blocks. Adjacency is
//    face adjacency (6-neighbourhood) between occupied cells taken from FExoStructure::CellToBlock. Cells that belong to
//    incomplete or non-conducting blocks are ignored, so an incomplete block never joins a component and never bridges
//    two complete blocks. Every complete conducting block (even an isolated one) gets a component id >= 0; all other
//    blocks get -1. Ids are assigned densely (0..K-1) in order of first block index, so they are deterministic.
//  * Each component is balanced independently every tick:
//      Gen        = sum of producer outputs (gross W)
//      AvailGen   = Gen * (1 - LineLoss)      <- line loss is applied once, at the structure grid, before loads/charging
//      Demand     = sum of consumer demands (W) this tick
//      deficit  (AvailGen <  Demand): batteries in Auto/DischargeOnly mode are planned to discharge, in block index
//                                     order, up to min(deficit, MaxDischargeW, ChargeWh*3600/Dt). Supply = AvailGen +
//                                     planned discharge. Consumers are then served in block index order, ALL-OR-NOTHING
//                                     (a consumer is either powered with its full demand or unpowered with 0 W). Finally
//                                     the discharge is clamped to the energy actually consumed above AvailGen
//                                     (ActualUse - AvailGen), so no battery energy is burnt for power nobody used.
//      surplus  (AvailGen >= Demand): all consumers are served; the unused delivered power charges batteries in
//                                     Auto/ChargeOnly mode in block index order, up to
//                                     min(surplus, MaxChargeW, (Cap - ChargeWh)*3600/Dt).
//      Batteries only move energy through flow*Dt/3600 Wh and ChargeWh stays clamped to [0, Cap].
//  * Totals: TotalGenW = sum OutPowerW (gross), TotalUseW = sum InPowerW (actually consumed), TotalChargeW = sum
//    ChargeW, TotalDischargeW = sum DischargeW, StoredWh/CapacityWh = sum over COMPLETE batteries (disabled batteries
//    still store energy), BalanceW = TotalGenW - TotalUseW - TotalChargeW + TotalDischargeW (line loss is not
//    subtracted explicitly; it shows up as generation that is neither consumed nor stored).
//  * Cost: RebuildComponents is O(occupied cells) map lookups (union-find with path compression); TickStructure is
//    O(blocks + adjacent cell pairs) per call — called at ~10 Hz. Not real-time critical, no per-tick heap churn beyond
//    a handful of small arrays proportional to the block count.

#include "Construction/ExoPowerNetwork.h"
#include "Construction/ExoBlockRegistry.h"

#include <type_traits>

namespace ExoPower
{
	namespace
	{
		/** Power comparison tolerance in watts (all-or-nothing consumer service; avoids float noise at exact boundaries). */
		constexpr float PowerEps = 1e-4f;
		constexpr float SecondsPerHour = 3600.0f;

		// Stage 5.2: consumer demand is always Def.PowerUseW (refiner 40 W, assembler 60 W, assembler_advanced 120 W).
		// RequestedPowerW remains informational (recipe PowerW for UI); it does not override the nominal demand.

		// ------------------------------------------------------------------------------------------- helpers
		FORCEINLINE void EnsureRegistryOnce()
		{
			static bool bEnsured = false;
			if (!bEnsured)
			{
				ExoBlocks::EnsureInit();
				bEnsured = true;
			}
		}

		FORCEINLINE bool IsStoreDef(const FExoBlockDef* Def)
		{
			return Def != nullptr && Def->bStoresPower && Def->PowerCapWh > 0.0f;
		}

		FORCEINLINE float ClampChargeWh(float Wh, const FExoBlockDef& Def)
		{
			const float Cap = FMath::Max(0.0f, Def.PowerCapWh);
			return FMath::Clamp(FMath::IsFinite(Wh) ? Wh : 0.0f, 0.0f, Cap);
		}

		struct FExoPowerUnionFind
		{
			TArray<int32> Parent;

			explicit FExoPowerUnionFind(int32 Num)
			{
				Parent.SetNumUninitialized(Num);
				for (int32 i = 0; i < Num; ++i)
				{
					Parent[i] = i;
				}
			}

			int32 Find(int32 X)
			{
				int32 Root = X;
				while (Parent[Root] != Root)
				{
					Root = Parent[Root];
				}
				while (Parent[X] != Root)
				{
					const int32 Next = Parent[X];
					Parent[X] = Root;
					X = Next;
				}
				return Root;
			}

			/** Always attaches the larger root under the smaller one: canonical roots make component ids deterministic. */
			void Union(int32 A, int32 B)
			{
				A = Find(A);
				B = Find(B);
				if (A == B)
				{
					return;
				}
				if (A < B)
				{
					Parent[B] = A;
				}
				else
				{
					Parent[A] = B;
				}
			}
		};

		const FIntVector GExoPowerFaceDirs[6] = {
			FIntVector(1, 0, 0), FIntVector(-1, 0, 0),
			FIntVector(0, 1, 0), FIntVector(0, -1, 0),
			FIntVector(0, 0, 1), FIntVector(0, 0, -1)
		};
	}

	// =================================================================================================== Stage 5.8 generation models
	// Legacy names kept for the self-test commandlet: they delegate to ExoPowerGen (see ExoPowerGen.h).
	float WindHeightFactor(float HubHeightAboveGroundCm)
	{
		return ExoPowerGen::WindShearFactor(HubHeightAboveGroundCm);
	}

	float WindCurve(float HubSpeedMps)
	{
		return ExoPowerGen::WindPowerCurve(HubSpeedMps);
	}

	float WindTurbineOutputW(const FExoBlockDef& Def, float HubHeightAboveGroundCm, float WindSpeedAtRefMps, bool bEnabledAndComplete)
	{
		return ExoPowerGen::WindTurbineOutputW(Def, HubHeightAboveGroundCm, WindSpeedAtRefMps, bEnabledAndComplete);
	}

	float SolarPanelOutputW(const FExoBlockDef& Def, const FVector& PanelNormalWorld, const FVector& SunDirWorld,
		float Daylight01, float CloudCover01, bool bEnabledAndComplete, float DiffuseFraction, float CloudAtten, float Scale)
	{
		return ExoPowerGen::SolarPanelOutputW(Def, PanelNormalWorld, SunDirWorld, Daylight01, CloudCover01, bEnabledAndComplete, DiffuseFraction, CloudAtten, Scale);
	}

	namespace
	{
		/** Median of 1..3 samples (insertion sort on a fixed 3-slot buffer). */
		float MedianSmall(const float* Values, int32 Num)
		{
			float Tmp[3] = { 0.0f, 0.0f, 0.0f };
			const int32 N = FMath::Clamp(Num, 0, 3);
			for (int32 i = 0; i < N; ++i)
			{
				float V = Values[i];
				int32 j = i - 1;
				while (j >= 0 && Tmp[j] > V)
				{
					Tmp[j + 1] = Tmp[j];
					--j;
				}
				Tmp[j + 1] = V;
			}
			return N > 0 ? Tmp[N / 2] : 0.0f;
		}
	}

	ExoPowerGen::FHydroSample SampleHydro(const FExoStructure& S, const FExoBlockInstance& Inst, const FExoBlockDef& Def, const FExoPowerEnv& Env)
	{
		ExoPowerGen::FHydroSample Out;
		const FIntVector Size = ExoBlocks::SizeCellsFor(Def, S.GridKind);
		const float CellCm = (S.GridKind == 1) ? 25.0f : 100.0f;
		const float LenCm = Size.X * CellCm;
		const float WidthCm = Size.Y * CellCm;
		const float HeightCm = Size.Z * CellCm;
		Out.BlockWidthM = WidthCm * 0.01f;

		const FQuat BlockRot = Inst.LocalRot.GetNormalized();
		const FVector Half(Size.X * CellCm * 0.5f, Size.Y * CellCm * 0.5f, Size.Z * CellCm * 0.5f);
		const FVector LocalMin = S.CellToLocalCm(Inst.Cell);
		const FVector CenterLocal = LocalMin + BlockRot.RotateVector(Half);
		const FVector CenterWorld = S.OriginCm + S.Rotation.RotateVector(CenterLocal);
		const FQuat WorldBlockRot = (S.Rotation * BlockRot).GetNormalized();
		const FVector FlowDir = WorldBlockRot.RotateVector(FVector(1.0, 0.0, 0.0)).GetSafeNormal(1e-6);
		const FVector WidthDir = WorldBlockRot.RotateVector(FVector(0.0, 1.0, 0.0)).GetSafeNormal(1e-6);
		const FVector UpDir = WorldBlockRot.RotateVector(FVector(0.0, 0.0, 1.0)).GetSafeNormal(1e-6);

		// Block bottom = lowest corner of the oriented box (upright blocks: centre Z - height/2).
		const double HalfExtentZ = FMath::Abs(UpDir.Z) * Half.Z + FMath::Abs(WidthDir.Z) * Half.Y + FMath::Abs(FlowDir.Z) * Half.X;
		Out.BlockBottomZcm = static_cast<float>(CenterWorld.Z - HalfExtentZ);

		if (!Env.WaterColumnAt)
		{
			return Out;
		}

		static const float RingOffsetsCm[3] = { 60.0f, 160.0f, 260.0f };
		static const float WidthFracs[3] = { -0.35f, 0.0f, 0.35f }; // inside the block width across the channel
		float MaxSpeedCmS = 0.0f;

		auto SampleSide = [&](float SideSign, bool& bWet, float& OutSurfaceZ)
		{
			bWet = false;
			OutSurfaceZ = 0.0f;
			for (int32 Ring = 0; Ring < 3; ++Ring)
			{
				const float Offset = Half.X + RingOffsetsCm[Ring];
				float Surfaces[3] = { 0.0f, 0.0f, 0.0f };
				int32 NumSamples = 0;
				float RingMaxSpeed = 0.0f;
				for (int32 k = 0; k < 3; ++k)
				{
					const FVector P = CenterWorld + FlowDir * (SideSign * Offset) + WidthDir * (WidthFracs[k] * WidthCm);
					float SurfZ = 0.0f;
					float SpeedCmS = 0.0f;
					if (Env.WaterColumnAt(static_cast<float>(P.X), static_cast<float>(P.Y), SurfZ, SpeedCmS) && FMath::IsFinite(SurfZ))
					{
						Surfaces[NumSamples++] = SurfZ;
						if (FMath::IsFinite(SpeedCmS) && SpeedCmS > RingMaxSpeed)
						{
							RingMaxSpeed = SpeedCmS;
						}
					}
				}
				const int32 Need = (Ring < 2) ? 2 : 1;
				if (NumSamples >= Need)
				{
					bWet = true;
					OutSurfaceZ = MedianSmall(Surfaces, NumSamples);
					if (RingMaxSpeed > MaxSpeedCmS)
					{
						MaxSpeedCmS = RingMaxSpeed;
					}
					return;
				}
			}
		};

		SampleSide(-1.0f, Out.bUpstreamWet, Out.UpstreamSurfaceZcm); // local -X face
		SampleSide(+1.0f, Out.bDownstreamWet, Out.DownstreamSurfaceZcm); // local +X face
		Out.MaxFlowSpeedCmS = MaxSpeedCmS;
		return Out;
	}

	// =================================================================================================== RebuildComponents
	void RebuildComponents(FExoStructure& S)
	{
		EnsureRegistryOnce();

		const int32 Num = S.Blocks.Num();
		FExoPowerUnionFind UF(Num);
		TArray<uint8> bConducting;
		bConducting.SetNumZeroed(Num);

		for (int32 i = 0; i < Num; ++i)
		{
			const FExoBlockInstance& Inst = S.Blocks[i];
			if (!Inst.IsComplete())
			{
				continue;
			}
			const FExoBlockDef* Def = ExoBlocks::Find(Inst.DefId);
			if (Def && Def->bConductive)
			{
				bConducting[i] = 1;
			}
		}

		auto IsConducting = [&bConducting, Num](int32 BlockIdx) -> bool
		{
			return BlockIdx >= 0 && BlockIdx < Num && bConducting[BlockIdx] != 0;
		};

		// Union complete conducting blocks that own face-adjacent occupied cells. Cells belonging to incomplete or
		// non-conducting blocks are skipped, so they can neither join nor bridge components.
		if (Num > 0)
		{
			for (const TPair<FIntVector, int32>& Pair : S.CellToBlock)
			{
				const int32 A = Pair.Value;
				if (!IsConducting(A))
				{
					continue;
				}
				for (int32 DirIdx = 0; DirIdx < 6; ++DirIdx)
				{
					const int32* Found = S.CellToBlock.Find(Pair.Key + GExoPowerFaceDirs[DirIdx]);
					if (Found && *Found != A && IsConducting(*Found))
					{
						UF.Union(A, *Found);
					}
				}
			}
		}

		// Assign dense component ids in ascending first-block order.
		TMap<int32, int32> RootToId;
		RootToId.Reserve(Num);
		int32 NextId = 0;
		for (int32 i = 0; i < Num; ++i)
		{
			FExoBlockInstance& Inst = S.Blocks[i];
			if (bConducting[i] == 0)
			{
				Inst.PowerComponent = -1;
				continue;
			}
			const int32 Root = UF.Find(i);
			int32& Id = RootToId.FindOrAdd(Root, -1);
			if (Id < 0)
			{
				Id = NextId++;
			}
			Inst.PowerComponent = Id;
		}
	}

	// =================================================================================================== TickStructure
	void TickStructure(FExoStructure& S, const FExoPowerEnv& Env, float Dt)
	{
		EnsureRegistryOnce();

		const int32 Num = S.Blocks.Num();
		if (Num == 0)
		{
			S.TotalGenW = 0.0f;
			S.TotalUseW = 0.0f;
			S.TotalChargeW = 0.0f;
			S.TotalDischargeW = 0.0f;
			S.StoredWh = 0.0f;
			S.CapacityWh = 0.0f;
			S.BalanceW = 0.0f;
			return;
		}

		// ---- 1. Reset the per-block snapshot, resolve defs, clamp battery state and validate component caches.
		TArray<const FExoBlockDef*> Defs;
		Defs.SetNumUninitialized(Num);
		bool bComponentsStale = false;

		for (int32 i = 0; i < Num; ++i)
		{
			FExoBlockInstance& Inst = S.Blocks[i];
			Inst.OutPowerW = 0.0f;
			Inst.InPowerW = 0.0f;
			Inst.ChargeW = 0.0f;
			Inst.DischargeW = 0.0f;
			Inst.bPowered = false;

			const FExoBlockDef* Def = ExoBlocks::Find(Inst.DefId);
			Defs[i] = Def;

			// Stage 5.8 lights: a complete, enabled light block always requests its rated PowerUseW (no recipe / machine
			// state); a disabled or incomplete light requests nothing. The demand is served proportionally in 3c-ter.
			if (Def && Def->Family == EExoBlockFamily::Light)
			{
				Inst.bRequestPower = Inst.IsComplete() && Inst.bEnabled;
			}

			if (Def && Def->bStoresPower)
			{
				// Stored energy is always a valid amount inside the battery, even when disabled or incomplete.
				Inst.ChargeWh = ClampChargeWh(Inst.ChargeWh, *Def);
			}

			const bool bConducting = Inst.IsComplete() && Def != nullptr && Def->bConductive;
			if (bConducting != (Inst.PowerComponent >= 0) || (bConducting && Inst.PowerComponent >= Num))
			{
				// Newly completed / added / removed / reindexed blocks: the cached ids do not match the occupancy.
				bComponentsStale = true;
			}
		}

		if (bComponentsStale)
		{
			RebuildComponents(S);
		}

		// ---- 2. Group blocks by component (ascending block index inside each group => deterministic priority).
		TArray<TArray<int32>> Components;
		for (int32 i = 0; i < Num; ++i)
		{
			const int32 Comp = S.Blocks[i].PowerComponent;
			if (Comp >= 0)
			{
				if (Components.Num() <= Comp)
				{
					Components.SetNum(Comp + 1);
				}
				Components[Comp].Add(i);
			}
		}

		const float Daylight = FMath::Clamp(FMath::IsFinite(Env.Daylight01) ? Env.Daylight01 : 0.0f, 0.0f, 1.0f);
		const FVector SunDir = Env.SunDirWorld.GetSafeNormal(); // zero vector if input is degenerate
		const float Eff = FMath::Clamp(1.0f - LineLoss, 0.0f, 1.0f);
		const float SimDt = (FMath::IsFinite(Dt) && Dt > 0.0f) ? Dt : 0.0f;
		const bool bCanStoreEnergy = SimDt > 0.0f;
		const float WindSpeed = (FMath::IsFinite(Env.WindSpeedMps) && Env.WindSpeedMps > 0.0f) ? Env.WindSpeedMps : 0.0f;
		// Stage 5.8 generation tunables (cvars Exo.Power.*).
		const ExoPowerGen::FTunables GenT = ExoPowerGen::GetTunables();
		const float CloudCover = FMath::Clamp(FMath::Max(FMath::IsFinite(Env.CloudCover01) ? Env.CloudCover01 : 0.0f, GenT.CloudCover), 0.0f, 1.0f);
		const float WindRefSpeedMps = (Env.WindRefHeightCm > 0.0f && WindSpeed > 0.0f)
			? WindSpeed / ExoPowerGen::WindShearFactor(Env.WindRefHeightCm, GenT.WindShearAlpha)
			: WindSpeed; // Env wind is defined at WindRefHeightCm (10 m): rescale to the 10 m reference used by the shear law

		// ---- 3. Balance each component independently.
		for (int32 CompIdx = 0; CompIdx < Components.Num(); ++CompIdx)
		{
			const TArray<int32>& Indices = Components[CompIdx];
			const int32 Count = Indices.Num();
			if (Count == 0)
			{
				continue;
			}

			TArray<float> Demand;
			Demand.SetNumZeroed(Count);
			TArray<float> PlannedDischarge;
			PlannedDischarge.SetNumZeroed(Count);

			// ---- 3a. Producer output and consumer demand.
			float Gen = 0.0f;          // gross reported OutPowerW sum (structure TotalGenW)
			float DeliveredGen = 0.0f; // line-loss-net power available to this component
			float DemandTotal = 0.0f;

			for (int32 k = 0; k < Count; ++k)
			{
				const int32 BlockIdx = Indices[k];
				FExoBlockInstance& Inst = S.Blocks[BlockIdx];
				const FExoBlockDef* Def = Defs[BlockIdx];
				if (!Def || !Inst.IsComplete())
				{
					continue; // defensive: incomplete blocks never carry PowerComponent >= 0
				}
				if (!Inst.bEnabled)
				{
					continue; // disabled functional blocks produce/consume/store nothing
				}

				if (Def->bGeneratesPower)
				{
					if (Def->Family == EExoBlockFamily::WindTurbine)
					{
						// Stage 5.8 wind turbine: hub world position = structure transform * (block min corner + LocalRot *
						// RotorOffsetCm). Hub height above terrain comes from Env.GroundZAt (fallback: structure origin Z).
						// Reference wind at 10 m is sheared to the hub height, cubic power curve, net of line loss.
						const FVector HubLocal = S.CellToLocalCm(Inst.Cell) + Inst.LocalRot.RotateVector(Def->RotorOffsetCm);
						const FVector HubWorld = S.OriginCm + S.Rotation.RotateVector(HubLocal);
						float GroundZ = static_cast<float>(S.OriginCm.Z);
						if (Env.GroundZAt)
						{
							float SampledGroundZ = 0.0f;
							if (Env.GroundZAt(static_cast<float>(HubWorld.X), static_cast<float>(HubWorld.Y), SampledGroundZ) && FMath::IsFinite(SampledGroundZ))
							{
								GroundZ = SampledGroundZ;
							}
						}
						const float HubHeightCm = static_cast<float>(HubWorld.Z) - GroundZ;
						Inst.OutPowerW = ExoPowerGen::WindTurbineOutputW(*Def, HubHeightCm, WindRefSpeedMps, true, GenT.WindScale, GenT.WindShearAlpha, LineLoss);
						Gen += Inst.OutPowerW;
						DeliveredGen += Inst.OutPowerW;
					}
					else if (Def->Family == EExoBlockFamily::HydroTurbine)
					{
						// Stage 5.8 hydro generator: head = |water surface difference between the two opposite faces along
						// local X| + run-of-river kinetic term, sampled from the live/baseline water columns. Net of line loss.
						const ExoPowerGen::FHydroSample Sample = SampleHydro(S, Inst, *Def, Env);
						const float OutNetW = ExoPowerGen::HydroTurbineOutputW(*Def, Sample, GenT.HydroScale) * Eff;
						Inst.OutPowerW = FMath::IsFinite(OutNetW) ? FMath::Max(0.0f, OutNetW) : 0.0f;
						Gen += Inst.OutPowerW;
						DeliveredGen += Inst.OutPowerW;
					}
					else
					{
						// Stage 5.8 solar: panel world normal = Structure.Rotation * LocalRot * Up; cosine incidence +
						// atmospheric attenuation (air mass) + diffuse sky component; cloud cover attenuates direct.
						const FVector WorldNormal = (S.Rotation * Inst.LocalRot.RotateVector(FVector::UpVector)).GetSafeNormal();
						const float OutW = ExoPowerGen::SolarPanelOutputW(*Def, WorldNormal, SunDir, Daylight, CloudCover, true,
							GenT.SolarDiffuse, GenT.SolarCloudAtten, GenT.SolarScale);
						Inst.OutPowerW = FMath::IsFinite(OutW) ? FMath::Max(0.0f, OutW) : 0.0f;
						Gen += Inst.OutPowerW;
						DeliveredGen += Inst.OutPowerW * Eff;
					}
				}

				// Stage 5.6 vehicle parts: dynamic demand = the block's RequestedPowerW (set by StepVehiclePhysics: idle +
				// drive need + steering, 0 for DriveMode off), clamped to a sane maximum. Machines keep Def.PowerUseW.
				const bool bVehicleConsumer = Def->VehiclePart != EExoVehiclePart::None;
				if ((Def->bConsumesPower || bVehicleConsumer) && Inst.bRequestPower)
				{
					float D = 0.0f;
					if (bVehicleConsumer)
					{
						D = FMath::IsFinite(Inst.RequestedPowerW) ? FMath::Clamp(Inst.RequestedPowerW, 0.0f, 400000.0f) : 0.0f;
					}
					else
					{
						// Stage 5.2: demand is always the nominal Def.PowerUseW (RequestedPowerW is informational only).
						D = FMath::Max(0.0f, Def->PowerUseW);
					}
					if (FMath::IsFinite(D) && D > 0.0f)
					{
						Demand[k] = D;
						DemandTotal += D;
					}
				}
			}

			const float AvailGen = DeliveredGen;

			// ---- 3b. Deficit branch: plan battery discharge (Auto / DischargeOnly) in block index order.
			float TotalPlannedDischarge = 0.0f;
			if (AvailGen < DemandTotal)
			{
				float Deficit = DemandTotal - AvailGen;
				for (int32 k = 0; k < Count && Deficit > 0.0f; ++k)
				{
					const int32 BlockIdx = Indices[k];
					const FExoBlockInstance& Inst = S.Blocks[BlockIdx];
					const FExoBlockDef* Def = Defs[BlockIdx];
					if (!Def || !Inst.IsComplete() || !Inst.bEnabled || !IsStoreDef(Def))
					{
						continue;
					}
					if (Inst.BatteryMode == EExoBatteryMode::ChargeOnly)
					{
						continue;
					}
					const float MaxDischargeW = FMath::Max(0.0f, Def->MaxDischargeW);
					const float EnergyLimitedW = bCanStoreEnergy ? (FMath::Max(0.0f, Inst.ChargeWh) * SecondsPerHour / SimDt) : 0.0f;
					const float P = FMath::Min3(Deficit, MaxDischargeW, EnergyLimitedW);
					if (P > 0.0f)
					{
						PlannedDischarge[k] = P;
						TotalPlannedDischarge += P;
						Deficit -= P;
					}
				}
			}

			// ---- 3c. Serve consumers in block index order, all-or-nothing, from AvailGen + planned discharge.
			float Remaining = AvailGen + TotalPlannedDischarge;
			float ActualUse = 0.0f;
			for (int32 k = 0; k < Count; ++k)
			{
				const float D = Demand[k];
				if (D <= 0.0f)
				{
					continue; // not requesting (bPowered stays false, InPowerW stays 0)
				}
				// Stage 5.8 lights are not all-or-nothing: they take whatever power is left after machines and vehicle
				// units and dim proportionally (3c-ter below), so they must not consume the budget here.
				// Stage 5.9.2 vehicle drives are also NOT all-or-nothing: they are served together in 3c-bis below, split
				// PROPORTIONALLY to demand. Serving them here in block order starved the last wheel(s) whenever the bank was
				// slightly below total demand (the demo rover's 8 kW bank vs 4 x 2 kW + idle): 3-wheel drive pulled the rover
				// into a yaw and stalled it on slopes. Machine consumers keep the all-or-nothing rule.
				const FExoBlockDef* KDef = Defs[Indices[k]];
				if (KDef && (KDef->Family == EExoBlockFamily::Light || KDef->VehiclePart != EExoVehiclePart::None))
				{
					continue;
				}
				if (Remaining + PowerEps >= D)
				{
					FExoBlockInstance& Inst = S.Blocks[Indices[k]];
					Inst.bPowered = true;
					Inst.InPowerW = D;
					ActualUse += D;
					Remaining = FMath::Max(0.0f, Remaining - D);
				}
			}

			// ---- 3c-bis. Stage 5.6/5.9.2: vehicle drives accept partial power when the supply is below their demand (the drive
			// force scales with the supplied power). ALL vehicle units are served here together, proportionally to their demand
			// (water-filling): equal wheels get equal watts, so partial supply never breaks the left/right / front/rear symmetry
			// and never starves the last units in block order. Machine consumers keep the all-or-nothing rule above.
			if (Remaining > PowerEps)
			{
				float VehDemandLeft = 0.0f;
				for (int32 k = 0; k < Count; ++k)
				{
					if (Demand[k] <= 0.0f)
					{
						continue;
					}
					const FExoBlockInstance& Inst = S.Blocks[Indices[k]];
					if (Inst.InPowerW > 0.0f)
					{
						continue;
					}
					const FExoBlockDef* Def = Defs[Indices[k]];
					if (Def && Def->VehiclePart != EExoVehiclePart::None)
					{
						VehDemandLeft += Demand[k];
					}
				}
				if (VehDemandLeft > PowerEps)
				{
					const float Share = FMath::Min(Remaining, VehDemandLeft);
					float Given = 0.0f;
					for (int32 k = 0; k < Count; ++k)
					{
						if (Demand[k] <= 0.0f)
						{
							continue;
						}
						FExoBlockInstance& Inst = S.Blocks[Indices[k]];
						if (Inst.InPowerW > 0.0f)
						{
							continue;
						}
						const FExoBlockDef* Def = Defs[Indices[k]];
						if (!Def || Def->VehiclePart == EExoVehiclePart::None)
						{
							continue;
						}
						const float P = Share * (Demand[k] / VehDemandLeft);
						if (P > 0.0f)
						{
							Inst.InPowerW = P;
							Inst.bPowered = P + PowerEps >= Demand[k];
							ActualUse += P;
							Given += P;
						}
					}
					Remaining = FMath::Max(0.0f, Remaining - Given);
				}
			}

			// ---- 3c-ter. Stage 5.8 lights: proportional dimming. Whatever supply is left after the all-or-nothing
			// machines (3c) and the partial-power vehicle units (3c-bis) is shared between the still unserved light
			// blocks in proportion to their rated demand. InPowerW = supplied watts (<= PowerUseW) drives the light
			// intensity (ExoLights::PowerFraction = InPowerW / PowerUseW); bPowered is true only when fully served.
			// No supply left -> InPowerW stays 0 -> the light is off. Batteries cover light demand through the deficit
			// branch above (planned discharge includes the light demand), clamped to the energy actually used.
			if (Remaining > PowerEps)
			{
				float LightDemandLeft = 0.0f;
				for (int32 k = 0; k < Count; ++k)
				{
					if (Demand[k] <= 0.0f)
					{
						continue;
					}
					const FExoBlockInstance& Inst = S.Blocks[Indices[k]];
					if (Inst.InPowerW > 0.0f)
					{
						continue;
					}
					const FExoBlockDef* Def = Defs[Indices[k]];
					if (Def && Def->Family == EExoBlockFamily::Light)
					{
						LightDemandLeft += Demand[k];
					}
				}
				if (LightDemandLeft > PowerEps)
				{
					const float Share = FMath::Min(Remaining, LightDemandLeft);
					float Given = 0.0f;
					for (int32 k = 0; k < Count; ++k)
					{
						if (Demand[k] <= 0.0f)
						{
							continue;
						}
						FExoBlockInstance& Inst = S.Blocks[Indices[k]];
						if (Inst.InPowerW > 0.0f)
						{
							continue;
						}
						const FExoBlockDef* Def = Defs[Indices[k]];
						if (!Def || Def->Family != EExoBlockFamily::Light)
						{
							continue;
						}
						const float P = Share * (Demand[k] / LightDemandLeft);
						if (P > 0.0f)
						{
							Inst.InPowerW = P;
							Inst.bPowered = P + PowerEps >= Demand[k];
							ActualUse += P;
							Given += P;
						}
					}
					Remaining = FMath::Max(0.0f, Remaining - Given);
				}
			}

			// ---- 3d. Apply discharge, clamped to the energy actually consumed above AvailGen (never more than planned).
			if (TotalPlannedDischarge > 0.0f)
			{
				const float RequiredDischarge = FMath::Clamp(ActualUse - AvailGen, 0.0f, TotalPlannedDischarge);
				float LeftToAllocate = RequiredDischarge;
				for (int32 k = 0; k < Count && LeftToAllocate > 0.0f; ++k)
				{
					const float Planned = PlannedDischarge[k];
					if (Planned <= 0.0f)
					{
						continue;
					}
					const float Discharge = FMath::Min(Planned, LeftToAllocate);
					if (Discharge <= 0.0f)
					{
						continue;
					}
					const int32 BlockIdx = Indices[k];
					FExoBlockInstance& Inst = S.Blocks[BlockIdx];
					const FExoBlockDef* Def = Defs[BlockIdx];
					Inst.DischargeW = Discharge;
					Inst.ChargeWh = ClampChargeWh(Inst.ChargeWh - Discharge * SimDt / SecondsPerHour, *Def);
					LeftToAllocate -= Discharge;
				}
			}

			// ---- 3e. Surplus branch: charge batteries (Auto / ChargeOnly) in block index order.
			if (AvailGen >= DemandTotal)
			{
				float Surplus = FMath::Max(0.0f, AvailGen - ActualUse);
				for (int32 k = 0; k < Count && Surplus > 0.0f; ++k)
				{
					const int32 BlockIdx = Indices[k];
					FExoBlockInstance& Inst = S.Blocks[BlockIdx];
					const FExoBlockDef* Def = Defs[BlockIdx];
					if (!Def || !Inst.IsComplete() || !Inst.bEnabled || !IsStoreDef(Def))
					{
						continue;
					}
					if (Inst.BatteryMode == EExoBatteryMode::DischargeOnly)
					{
						continue;
					}
					const float MaxChargeW = FMath::Max(0.0f, Def->MaxChargeW);
					const float RoomWh = FMath::Max(0.0f, Def->PowerCapWh - Inst.ChargeWh);
					const float CapacityLimitedW = bCanStoreEnergy ? (RoomWh * SecondsPerHour / SimDt) : 0.0f;
					const float P = FMath::Min3(Surplus, MaxChargeW, CapacityLimitedW);
					if (P > 0.0f)
					{
						Inst.ChargeW = P;
						Inst.ChargeWh = ClampChargeWh(Inst.ChargeWh + P * SimDt / SecondsPerHour, *Def);
						Surplus -= P;
					}
				}
			}
		}

		// ---- 4. Structure aggregates (computed from the per-block snapshot so they always agree with it).
		float TotalGenW = 0.0f;
		float TotalUseW = 0.0f;
		float TotalChargeW = 0.0f;
		float TotalDischargeW = 0.0f;
		float StoredWh = 0.0f;
		float CapacityWh = 0.0f;

		for (int32 i = 0; i < Num; ++i)
		{
			const FExoBlockInstance& Inst = S.Blocks[i];
			TotalGenW += Inst.OutPowerW;
			TotalUseW += Inst.InPowerW;
			TotalChargeW += Inst.ChargeW;
			TotalDischargeW += Inst.DischargeW;

			const FExoBlockDef* Def = Defs[i];
			if (Def && Inst.IsComplete() && IsStoreDef(Def))
			{
				StoredWh += Inst.ChargeWh;
				CapacityWh += Def->PowerCapWh;
			}
		}

		S.TotalGenW = TotalGenW;
		S.TotalUseW = TotalUseW;
		S.TotalChargeW = TotalChargeW;
		S.TotalDischargeW = TotalDischargeW;
		S.StoredWh = StoredWh;
		S.CapacityWh = CapacityWh;
		S.BalanceW = TotalGenW - TotalUseW - TotalChargeW + TotalDischargeW;
	}

	// =================================================================================================== SelfTests
	namespace
	{
		const TCHAR* const DefId_Solar = TEXT("solar_panel");
		const TCHAR* const DefId_BatteryLarge = TEXT("battery_large");
		const TCHAR* const DefId_BatterySmall = TEXT("battery_small");
		const TCHAR* const DefId_Refiner = TEXT("refiner");
		const TCHAR* const DefId_Assembler = TEXT("assembler");
		const TCHAR* const DefId_StoneWall = TEXT("stone_wall");
		const TCHAR* const DefId_WoodWall = TEXT("wood_wall");
		const TCHAR* const DefId_WoodBlock = TEXT("wood_block");
		const TCHAR* const DefId_StoneBlock = TEXT("stone_block");

		FExoStructure MakeTestStructure()
		{
			FExoStructure S;
			S.Id = 1;
			S.GridKind = 0; // Big grid (1 m cells)
			S.Rotation = FQuat::Identity;
			S.Version = 0;
			S.bDirtyPower = 0;
			return S;
		}

		/** Adds a complete-by-default block and registers its full footprint in S.CellToBlock (independent of ExoStructure.cpp). */
		int32 AddBlockRaw(FExoStructure& S, const TCHAR* DefId, const FIntVector& Cell, uint8 Progress = 100)
		{
			const FName DefName(DefId);
			const FExoBlockDef* Def = ExoBlocks::Find(DefName);
			FExoBlockInstance Inst;
			Inst.Index = S.Blocks.Num();
			Inst.DefId = DefName;
			Inst.Cell = Cell;
			Inst.Progress = Progress;
			Inst.PowerComponent = -1;
			const int32 Index = S.Blocks.Add(Inst);

			FIntVector Size(1, 1, 1);
			if (Def)
			{
				Size = ExoBlocks::SizeCellsFor(*Def, S.GridKind);
			}
			Size.X = FMath::Max(1, Size.X);
			Size.Y = FMath::Max(1, Size.Y);
			Size.Z = FMath::Max(1, Size.Z);
			for (int32 X = 0; X < Size.X; ++X)
			{
				for (int32 Y = 0; Y < Size.Y; ++Y)
				{
					for (int32 Z = 0; Z < Size.Z; ++Z)
					{
						S.CellToBlock.Add(Cell + FIntVector(X, Y, Z), Index);
					}
				}
			}
			return Index;
		}

		/** X footprint (cells) of a block def on the Big grid; 1 if unknown. */
		int32 FootprintX(const TCHAR* DefId)
		{
			if (const FExoBlockDef* Def = ExoBlocks::Find(FName(DefId)))
			{
				return FMath::Max(1, ExoBlocks::SizeCellsFor(*Def, 0).X);
			}
			return 1;
		}

		FExoPowerEnv MakeEnv(const FVector& SunDir, float Daylight)
		{
			FExoPowerEnv E;
			E.SunDirWorld = SunDir;
			E.Daylight01 = Daylight;
			return E;
		}

		FExoPowerEnv UpEnv(float Daylight = 1.0f)
		{
			return MakeEnv(FVector(0.0, 0.0, 1.0), Daylight);
		}
	}

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		EnsureRegistryOnce();

		auto Check = [&OutPass, &OutFail](bool bOk, const FString& Name)
		{
			const FString Line = FString(TEXT("ExoPower: ")) + Name;
			if (bOk)
			{
				OutPass.Add(Line);
			}
			else
			{
				OutFail.Add(Line);
			}
		};
		auto Near = [](float A, float B, float Tol = 0.02f)
		{
			return FMath::IsNearlyEqual(A, B, Tol);
		};
		auto NearWh = [](float A, float B, float Tol = 1e-4f)
		{
			return FMath::IsNearlyEqual(A, B, Tol);
		};

		const FExoBlockDef* SolarDef = ExoBlocks::Find(FName(DefId_Solar));
		const FExoBlockDef* BigBatDef = ExoBlocks::Find(FName(DefId_BatteryLarge));
		const FExoBlockDef* SmallBatDef = ExoBlocks::Find(FName(DefId_BatterySmall));
		const FExoBlockDef* RefinerDef = ExoBlocks::Find(FName(DefId_Refiner));
		const FExoBlockDef* AssemblerDef = ExoBlocks::Find(FName(DefId_Assembler));
		const FExoBlockDef* StoneWallDef = ExoBlocks::Find(FName(DefId_StoneWall));
		const FExoBlockDef* WoodWallDef = ExoBlocks::Find(FName(DefId_WoodWall));
		const FExoBlockDef* WoodBlockDef = ExoBlocks::Find(FName(DefId_WoodBlock));
		const FExoBlockDef* StoneBlockDef = ExoBlocks::Find(FName(DefId_StoneBlock));

		if (!SolarDef || !BigBatDef || !SmallBatDef || !RefinerDef || !AssemblerDef || !StoneWallDef || !WoodWallDef || !WoodBlockDef || !StoneBlockDef)
		{
			OutFail.Add(TEXT("ExoPower: registry prerequisites missing (solar_panel/battery_large/battery_small/refiner/assembler/stone_wall/wood_wall/wood_block/stone_block)"));
			return;
		}
		if (!SolarDef->bGeneratesPower || SolarDef->PowerPeakW <= 0.0f
			|| !BigBatDef->bStoresPower || BigBatDef->PowerCapWh <= 0.0f || BigBatDef->MaxChargeW <= 0.0f || BigBatDef->MaxDischargeW <= 0.0f
			|| !SmallBatDef->bStoresPower || SmallBatDef->PowerCapWh <= 0.0f || SmallBatDef->MaxChargeW <= 0.0f || SmallBatDef->MaxDischargeW <= 0.0f
			|| !RefinerDef->bConsumesPower || RefinerDef->PowerUseW <= 0.0f
			|| !AssemblerDef->bConsumesPower || AssemblerDef->PowerUseW <= 0.0f
			|| !StoneWallDef->bConductive || !WoodWallDef->bConductive || !WoodBlockDef->bConductive || !StoneBlockDef->bConductive)
		{
			OutFail.Add(TEXT("ExoPower: registry block defs do not match the Stage 5 power contract (solar_panel/battery_large/battery_small/refiner/assembler/conductors)"));
			return;
		}

		const float Peak = SolarDef->PowerPeakW;
		const float Eff = 1.0f - LineLoss;
		const float UseRef = RefinerDef->PowerUseW;
		const float UseAsm = AssemblerDef->PowerUseW;
		const float BigCap = BigBatDef->PowerCapWh;
		const float BigChg = BigBatDef->MaxChargeW;
		const float BigDis = BigBatDef->MaxDischargeW;
		const float SmallCap = SmallBatDef->PowerCapWh;
		const float SmallChg = SmallBatDef->MaxChargeW;
		const float SmallDis = SmallBatDef->MaxDischargeW;
		const float H = SecondsPerHour;
		const FName SolarId(DefId_Solar);
		const FName BigBatId(DefId_BatteryLarge);
		const FName SmallBatId(DefId_BatterySmall);
		const FName RefinerId(DefId_Refiner);
		const FName AssemblerId(DefId_Assembler);
		const FName StoneWallId(DefId_StoneWall);
		const FName WoodWallId(DefId_WoodWall);
		const FName WoodBlockId(DefId_WoodBlock);

		// =========================================================================================== (a) conduction chain
		{
			FExoStructure S = MakeTestStructure();
			const int32 iSolar = AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iStone = AddBlockRaw(S, DefId_StoneWall, FIntVector(2, 0, 0));
			const int32 iWood = AddBlockRaw(S, DefId_WoodWall, FIntVector(3, 0, 0));
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(4, 0, 0));
			S.Blocks[iRef].bRequestPower = true;
			RebuildComponents(S);
			const int32 C = S.Blocks[iSolar].PowerComponent;
			Check(C >= 0 && S.Blocks[iStone].PowerComponent == C && S.Blocks[iWood].PowerComponent == C && S.Blocks[iRef].PowerComponent == C,
				TEXT("a1 conduction: complete solar_panel -> stone_wall -> wood_wall -> refiner share one PowerComponent"));
			RebuildComponents(S);
			Check(S.Blocks[iSolar].PowerComponent == C && S.Blocks[iStone].PowerComponent == C && S.Blocks[iWood].PowerComponent == C && S.Blocks[iRef].PowerComponent == C && C == 0,
				TEXT("a2 RebuildComponents is idempotent and deterministic (same dense id 0 on second call)"));
			TickStructure(S, UpEnv(1.0f), 0.1f);
			Check(Near(S.Blocks[iSolar].OutPowerW, Peak, 0.05f) && S.Blocks[iRef].bPowered && Near(S.Blocks[iRef].InPowerW, UseRef, 0.01f)
					&& Near(S.TotalGenW, Peak, 0.05f) && Near(S.TotalUseW, UseRef, 0.01f),
				TEXT("a3 chain delivers power: solar Out == PowerPeakW (500 W), refiner bPowered with InPowerW == 40 W, totals updated"));
		}

		// =========================================================================================== (b) incomplete breaks
		{
			FExoStructure S = MakeTestStructure();
			const int32 iSolar = AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iStone = AddBlockRaw(S, DefId_StoneWall, FIntVector(2, 0, 0));
			const int32 iWood = AddBlockRaw(S, DefId_WoodBlock, FIntVector(3, 0, 0), 50);
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(4, 0, 0));
			RebuildComponents(S);
			const int32 CS = S.Blocks[iSolar].PowerComponent;
			Check(CS >= 0 && S.Blocks[iStone].PowerComponent == CS,
				TEXT("b1 incomplete block: solar + adjacent stone_wall still form a component"));
			Check(S.Blocks[iWood].PowerComponent == -1,
				TEXT("b2 incomplete block (Progress 50) gets PowerComponent == -1"));
			Check(S.Blocks[iRef].PowerComponent >= 0 && S.Blocks[iRef].PowerComponent != CS,
				TEXT("b3 incomplete block breaks conduction: refiner lands in a separate component"));
			TickStructure(S, UpEnv(1.0f), 0.1f);
			Check(!S.Blocks[iRef].bPowered && S.Blocks[iRef].InPowerW == 0.0f && Near(S.Blocks[iSolar].OutPowerW, Peak, 0.05f) && S.TotalUseW == 0.0f,
				TEXT("b4 incomplete block in chain: consumer unpowered with 0 W, isolated solar still reports its output"));
		}

		// =========================================================================================== (c) solar scaling
		{
			FExoStructure S = MakeTestStructure();
			const int32 iSolar = AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			RebuildComponents(S);

			TickStructure(S, UpEnv(1.0f), 0.1f);
			Check(Near(S.Blocks[iSolar].OutPowerW, Peak, 0.05f) && Near(S.Blocks[iSolar].OutPowerW, 500.0f, 0.05f),
				TEXT("c1 solar: normal incidence (panel Up == SunDir), Daylight 1 -> Out == PowerPeakW == 500 W"));

			// Stage 5.8 model: direct (1-D)*cos(45)*Attn(45) + sky diffuse D*SkyView(Up=1)*Attn(45), D = 0.12.
			const FVector Sun45 = FVector(1.0, 0.0, 1.0).GetSafeNormal();
			const float Attn45 = ExoPowerGen::SolarAttenuation(static_cast<float>(Sun45.Z));
			const float Want45Factor = ((1.0f - 0.12f) * 0.70710678f + 0.12f) * Attn45;
			TickStructure(S, MakeEnv(Sun45, 1.0f), 0.1f);
			Check(Near(S.Blocks[iSolar].OutPowerW, Peak * Want45Factor, 0.05f) && S.Blocks[iSolar].OutPowerW > 333.0f && S.Blocks[iSolar].OutPowerW < 343.0f,
				TEXT("c2 solar: 45 deg sun (air mass 1.41, attenuation 0.910) -> (0.88*cos45 + 0.12)*0.910 == 0.6755 -> ~338 W (was 353.6 W in the pre-5.8 cosine-only model)"));

			TickStructure(S, MakeEnv(FVector(0.0, 0.0, -1.0), 1.0f), 0.1f);
			const float BehindSunOut = S.Blocks[iSolar].OutPowerW;
			TickStructure(S, MakeEnv(FVector(0.0, 0.0, -1.0), 0.0f), 0.1f);
			Check(BehindSunOut < 5.0f && S.Blocks[iSolar].OutPowerW == 0.0f,
				TEXT("c3 solar: sun behind the panel with Daylight 1 leaves only a tiny diffuse residual (< 5 W, direct dot <= 0); with Daylight 0 (night) -> exactly 0"));

			TickStructure(S, UpEnv(0.0f), 0.1f);
			Check(S.Blocks[iSolar].OutPowerW == 0.0f, TEXT("c4 solar: night (Daylight == 0) -> Out == 0"));

			TickStructure(S, UpEnv(0.5f), 0.1f);
			Check(Near(S.Blocks[iSolar].OutPowerW, Peak * 0.5f, 0.05f),
				TEXT("c5 solar: output scales linearly with Daylight (0.5 -> 250 W)"));

			TickStructure(S, UpEnv(5.0f), 0.1f);
			Check(Near(S.Blocks[iSolar].OutPowerW, Peak, 0.05f), TEXT("c6 solar: Daylight clamped to [0, 1]"));

			// Local panel rotation: roll 90 deg tilts the panel normal horizontal -> only the sky diffuse term remains under
			// the zenith sun (0.12 * 0.5 = 0.06 -> 30 W); tilted 45 deg towards the 45 deg sun it tracks the beam (N == L).
			const FQuat Roll90 = FRotator(0.0f, 0.0f, 90.0f).Quaternion();
			S.Blocks[iSolar].LocalRot = Roll90;
			TickStructure(S, UpEnv(1.0f), 0.1f);
			const float RolledZenithOut = S.Blocks[iSolar].OutPowerW;
			S.Blocks[iSolar].LocalRot = FQuat::FindBetweenNormals(FVector(0.0, 0.0, 1.0), Sun45);
			TickStructure(S, MakeEnv(Sun45, 1.0f), 0.1f);
			const float Tilted45Out = S.Blocks[iSolar].OutPowerW;
			Check(Near(RolledZenithOut, Peak * 0.06f, 0.05f) && Near(Tilted45Out, Peak * ((1.0f - 0.12f) + 0.12f * 0.85355339f) * Attn45, 0.1f) && Tilted45Out > 440.0f,
				TEXT("c7 solar: LocalRot rotates panel normal (rolled 90 deg under zenith sun: direct 0, only sky diffuse 0.12*0.5 -> 30 W; tilted 45 deg to face the 45 deg sun: ~445 W)"));

			// Structure rotation: pitch 90 deg tilts the whole structure's up axis (panel edge-on to the zenith sun -> 30 W);
			// with the structure pitched 45 deg the same 45 deg sun is tracked by the whole structure (~445 W).
			S.Blocks[iSolar].LocalRot = FQuat::Identity;
			const FQuat Pitch90 = FRotator(90.0f, 0.0f, 0.0f).Quaternion();
			S.Rotation = Pitch90;
			TickStructure(S, UpEnv(1.0f), 0.1f);
			const float StructZenithOut = S.Blocks[iSolar].OutPowerW;
			const FQuat Pitch45 = FRotator(45.0f, 0.0f, 0.0f).Quaternion(); // pitches +X up: Up -> (0, -sin45, cos45)
			S.Rotation = Pitch45;
			TickStructure(S, MakeEnv(Pitch45.RotateVector(FVector::UpVector), 1.0f), 0.1f);
			const float StructTrackedOut = S.Blocks[iSolar].OutPowerW;
			Check(Near(StructZenithOut, Peak * 0.06f, 0.05f) && StructTrackedOut > 440.0f && StructTrackedOut < 450.0f,
				TEXT("c8 solar: structure Rotation is applied to the panel normal (pitched 90 deg: 30 W diffuse at zenith; pitched 45 deg with the sun along the rotated normal: ~445 W)"));
		}

		// =========================================================================================== (d) battery charging
		{
			const float Dt = 1.0f;

			// d1/d2: single solar + big battery Auto, 1 s step -> 500 * 0.98 = 490 W charge.
			FExoStructure S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), Dt);
			const float Surplus1 = Peak * Eff;
			const float ExpCharge1 = FMath::Min3(Surplus1, BigChg, BigCap * H / Dt);
			Check(Near(S.Blocks[iBat].ChargeW, ExpCharge1, 0.05f) && S.Blocks[iBat].DischargeW == 0.0f && S.Blocks[iBat].ChargeWh > 0.0f
					&& NearWh(S.Blocks[iBat].ChargeWh, ExpCharge1 * Dt / H, 2e-4f) && Near(S.TotalChargeW, ExpCharge1, 0.05f),
				TEXT("d1 battery Auto charges from surplus: ChargeW == min(Gen*(1-LineLoss), MaxChargeW, capacity limit); ChargeWh += ChargeW*Dt/3600"));
			Check(Near(S.Blocks[iBat].ChargeW, Surplus1, 0.05f) && Near(S.Blocks[iBat].ChargeW, 490.0f, 0.05f) && S.Blocks[iBat].ChargeWh <= BigCap,
				TEXT("d2 line loss on charging: single 500 W solar delivers 490 W to the battery (ChargeWh == 490/3600 Wh)"));
			Check(NearWh(S.Blocks[iBat].ChargeWh, 490.0f / 3600.0f, 2e-4f), TEXT("d3 stored energy after 1 s: 490/3600 Wh stored in battery_large"));

			// d4: two panels -> surplus 980 W > MaxChargeW(500) -> rate-limited.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			AddBlockRaw(S, DefId_Solar, FIntVector(2, 0, 0));
			const int32 iBat3 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(4, 0, 0));
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), Dt);
			const float Surplus3 = 2.0f * Peak * Eff;
			const float ExpCharge3 = FMath::Min3(Surplus3, BigChg, BigCap * H / Dt);
			Check(Near(S.Blocks[iBat3].ChargeW, ExpCharge3, 0.05f) && Near(S.Blocks[iBat3].ChargeW, BigChg, 0.05f) && Near(S.Blocks[iBat3].ChargeW, 500.0f, 0.05f)
					&& Near(S.TotalGenW, 2.0f * Peak, 0.1f) && S.Blocks[iBat3].ChargeWh <= BigCap,
				TEXT("d4 battery_large caps charge at MaxChargeW == 500 W when surplus exceeds it (2 panels: 980 W surplus -> 500 W charge)"));

			// d5/d6: small battery rate cap (80 W).
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iSmall = AddBlockRaw(S, DefId_BatterySmall, FIntVector(2, 0, 0));
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), Dt);
			const float ExpSmall = FMath::Min3(Peak * Eff, SmallChg, SmallCap * H / Dt);
			Check(Near(S.Blocks[iSmall].ChargeW, ExpSmall, 0.05f) && Near(S.Blocks[iSmall].ChargeW, SmallChg, 0.05f) && Near(S.Blocks[iSmall].ChargeW, 80.0f, 0.05f)
					&& NearWh(S.Blocks[iSmall].ChargeWh, ExpSmall * Dt / H, 2e-4f),
				TEXT("d5 battery_small caps charge at MaxChargeW == 80 W (ChargeWh == 80/3600 Wh after 1 s)"));

			// d6/d7: capacity clamp on large battery: ~0.1 Wh headroom over 1 s -> ~360 W.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat5 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			S.Blocks[iBat5].ChargeWh = BigCap - 0.1f;
			const float Headroom5 = BigCap - S.Blocks[iBat5].ChargeWh; // exact float headroom (~0.1001 Wh at 2000 Wh)
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), Dt);
			const float ExpCharge5 = FMath::Min3(Peak * Eff, BigChg, Headroom5 * H / Dt);
			Check(Near(S.Blocks[iBat5].ChargeW, ExpCharge5, 0.05f) && ExpCharge5 < BigChg && Near(S.Blocks[iBat5].ChargeW, ExpCharge5, 0.05f)
					&& Near(S.Blocks[iBat5].ChargeWh, BigCap, 1e-3f) && S.Blocks[iBat5].ChargeWh <= BigCap,
				TEXT("d6 battery stops charging at PowerCapWh: ~0.1 Wh headroom -> ChargeW == headroom*3600/Dt (~360 W for Dt=1 s), ChargeWh == Cap (2000 Wh)"));
			TickStructure(S, UpEnv(1.0f), Dt);
			Check(S.Blocks[iBat5].ChargeW == 0.0f && Near(S.Blocks[iBat5].ChargeWh, BigCap, 1e-3f) && S.TotalChargeW == 0.0f,
				TEXT("d7 full battery absorbs no more charge (ChargeW == 0, ChargeWh == Cap)"));

			// d8: small battery capacity edge: ~0.001 Wh headroom -> ~3.6 W.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iSmall8 = AddBlockRaw(S, DefId_BatterySmall, FIntVector(2, 0, 0));
			S.Blocks[iSmall8].ChargeWh = SmallCap - 0.001f;
			const float Headroom8 = SmallCap - S.Blocks[iSmall8].ChargeWh; // exact float headroom (~0.00101 Wh at 250 Wh)
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), Dt);
			const float ExpSmall8 = FMath::Min3(Peak * Eff, SmallChg, Headroom8 * H / Dt);
			Check(Near(S.Blocks[iSmall8].ChargeW, ExpSmall8, 0.02f) && ExpSmall8 < SmallChg && ExpSmall8 < 5.0f
					&& NearWh(S.Blocks[iSmall8].ChargeWh, SmallCap, 2e-4f) && S.Blocks[iSmall8].ChargeWh <= SmallCap + 1e-5f,
				TEXT("d8 battery_small stops at PowerCapWh == 250 Wh (~0.001 Wh headroom -> ~3.6 W for Dt=1 s, ChargeWh == Cap)"));

			// d9: multi-tick energy integration (8 ticks of 0.25 s = 2 s at 490 W).
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat9 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			RebuildComponents(S);
			float AccWh = 0.0f;
			for (int32 t = 0; t < 8; ++t)
			{
				TickStructure(S, UpEnv(1.0f), 0.25f);
				AccWh += S.Blocks[iBat9].ChargeW * 0.25f / H;
			}
			Check(NearWh(S.Blocks[iBat9].ChargeWh, AccWh, 2e-4f) && NearWh(S.Blocks[iBat9].ChargeWh, Peak * Eff * 2.0f / H, 2e-4f)
					&& Near(S.TotalChargeW, Peak * Eff, 0.05f) && Near(S.TotalGenW, Peak, 0.05f),
				TEXT("d9 multi-tick energy conservation: ChargeWh == sum(ChargeW*Dt/3600) over 8 ticks of 0.25 s (490 W * 2 s = 0.2722 Wh)"));
		}

		// =========================================================================================== (e) discharge
		{
			const float Dt = 1.0f;

			// e1-e3: DischargeOnly covers deficit with Gen == 0.
			FExoStructure S = MakeTestStructure();
			const int32 iBat = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(0, 0, 0));
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(1, 0, 0));
			S.Blocks[iBat].ChargeWh = 100.0f;
			S.Blocks[iBat].BatteryMode = EExoBatteryMode::DischargeOnly;
			S.Blocks[iRef].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(0.0f), Dt);
			const float ExpDis = FMath::Min3(UseRef, BigDis, 100.0f * H / Dt);
			Check(S.Blocks[iRef].bPowered && Near(S.Blocks[iRef].InPowerW, UseRef, 0.01f) && Near(S.Blocks[iBat].DischargeW, ExpDis, 0.01f) && Near(S.Blocks[iBat].DischargeW, 40.0f, 0.01f),
				TEXT("e1 battery DischargeOnly covers deficit with Gen == 0: refiner bPowered, DischargeW == demand (40 W)"));
			Check(NearWh(S.Blocks[iBat].ChargeWh, 100.0f - ExpDis * Dt / H, 2e-4f) && S.Blocks[iBat].ChargeW == 0.0f
					&& Near(S.TotalUseW, UseRef, 0.01f) && Near(S.TotalDischargeW, ExpDis, 0.01f),
				TEXT("e2 discharge energy: ChargeWh decreases by DischargeW*Dt/3600; TotalUseW == 40 W, TotalDischargeW == 40 W"));
			Check(Near(S.BalanceW, 0.0f, 0.02f) && Near(S.StoredWh, S.Blocks[iBat].ChargeWh, 2e-4f) && Near(S.CapacityWh, BigCap, 0.01f),
				TEXT("e3 discharge totals: BalanceW == TotalGenW(0) - TotalUseW + TotalDischargeW == 0, StoredWh/CapacityWh set"));

			// e4: energy-limited battery cannot fully serve an all-or-nothing consumer -> stays unpowered, battery not drained.
			S = MakeTestStructure();
			const int32 iSmall = AddBlockRaw(S, DefId_BatterySmall, FIntVector(0, 0, 0));
			const int32 iRef4 = AddBlockRaw(S, DefId_Refiner, FIntVector(1, 0, 0));
			S.Blocks[iSmall].ChargeWh = 0.005f; // 0.005 Wh * 3600 / 1 s = 18 W available
			S.Blocks[iSmall].BatteryMode = EExoBatteryMode::DischargeOnly;
			S.Blocks[iRef4].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(0.0f), 1.0f);
			Check(!S.Blocks[iRef4].bPowered && S.Blocks[iRef4].InPowerW == 0.0f && S.Blocks[iSmall].DischargeW == 0.0f
					&& Near(S.Blocks[iSmall].ChargeWh, 0.005f, 1e-6f) && S.TotalUseW == 0.0f && S.TotalDischargeW == 0.0f,
				TEXT("e4 energy-limited battery (18 W for 1 s) cannot serve 40 W refiner (all-or-nothing): unpowered, DischargeW == 0, ChargeWh untouched"));

			// e5/e6: partial supply, priority by block index, discharge clamped to actual consumption.
			S = MakeTestStructure();
			const int32 iSmall6 = AddBlockRaw(S, DefId_BatterySmall, FIntVector(0, 0, 0));
			const int32 iRef6 = AddBlockRaw(S, DefId_Refiner, FIntVector(1, 0, 0));
			const int32 iAsm6 = AddBlockRaw(S, DefId_Assembler, FIntVector(3, 0, 0));
			S.Blocks[iSmall6].ChargeWh = 100.0f;
			S.Blocks[iSmall6].BatteryMode = EExoBatteryMode::DischargeOnly;
			S.Blocks[iRef6].bRequestPower = true;
			S.Blocks[iAsm6].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(0.0f), 1.0f);
			const float Planned6 = FMath::Min3(UseRef + UseAsm, SmallDis, 100.0f * H);
			Check(S.Blocks[iRef6].bPowered && Near(S.Blocks[iRef6].InPowerW, UseRef, 0.01f) && !S.Blocks[iAsm6].bPowered && S.Blocks[iAsm6].InPowerW == 0.0f
					&& S.Blocks[iSmall6].DischargeW <= Planned6 + 0.01f,
				TEXT("e5 partial battery supply: consumers served in block index order, all-or-nothing (refiner 40 W served, assembler 60 W not)"));
			Check(Near(S.Blocks[iSmall6].DischargeW, UseRef, 0.01f) && NearWh(S.Blocks[iSmall6].ChargeWh, 100.0f - UseRef / H, 2e-4f)
					&& Near(S.TotalUseW, UseRef, 0.01f) && Near(S.TotalDischargeW, UseRef, 0.01f),
				TEXT("e6 discharge clamped to actual consumption: DischargeW == TotalUseW == 40 W (80 W planned from deficit is reduced to 40 W)"));
		}

		// =========================================================================================== (f) ChargeOnly / disabled
		{
			// f1: ChargeOnly never discharges.
			FExoStructure S = MakeTestStructure();
			const int32 iBat = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(0, 0, 0));
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(1, 0, 0));
			S.Blocks[iBat].ChargeWh = 100.0f;
			S.Blocks[iBat].BatteryMode = EExoBatteryMode::ChargeOnly;
			S.Blocks[iRef].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(0.0f), 1.0f);
			Check(!S.Blocks[iRef].bPowered && S.Blocks[iRef].InPowerW == 0.0f && S.Blocks[iBat].DischargeW == 0.0f && S.Blocks[iBat].ChargeW == 0.0f
					&& S.Blocks[iBat].ChargeWh == 100.0f && S.TotalDischargeW == 0.0f,
				TEXT("f1 ChargeOnly battery never discharges: refiner unpowered, DischargeW == 0, ChargeWh unchanged"));

			// f2: ChargeOnly still charges from surplus.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat2 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			S.Blocks[iBat2].BatteryMode = EExoBatteryMode::ChargeOnly;
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			const float ExpC2 = FMath::Min3(Peak * Eff, BigChg, BigCap * H);
			Check(Near(S.Blocks[iBat2].ChargeW, ExpC2, 0.05f) && S.Blocks[iBat2].ChargeW > 0.0f && S.Blocks[iBat2].DischargeW == 0.0f,
				TEXT("f2 ChargeOnly battery charges from solar surplus (490 W) and never discharges"));

			// f3: DischargeOnly does not charge from surplus.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat3 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			S.Blocks[iBat3].BatteryMode = EExoBatteryMode::DischargeOnly;
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			Check(S.Blocks[iBat3].ChargeW == 0.0f && S.Blocks[iBat3].ChargeWh == 0.0f && S.Blocks[iBat3].DischargeW == 0.0f
					&& Near(S.TotalGenW, Peak, 0.05f) && Near(S.BalanceW, Peak, 0.05f),
				TEXT("f3 DischargeOnly battery does not charge from surplus (ChargeW == 0, ChargeWh unchanged, surplus curtailed)"));

			// f4/f5: disabled battery does not discharge and still stores its energy.
			S = MakeTestStructure();
			const int32 iBat4 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(0, 0, 0));
			const int32 iRef4 = AddBlockRaw(S, DefId_Refiner, FIntVector(1, 0, 0));
			S.Blocks[iBat4].ChargeWh = 100.0f;
			S.Blocks[iBat4].bEnabled = false;
			S.Blocks[iBat4].BatteryMode = EExoBatteryMode::Auto;
			S.Blocks[iRef4].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(0.0f), 1.0f);
			Check(!S.Blocks[iRef4].bPowered && S.Blocks[iBat4].DischargeW == 0.0f && S.Blocks[iBat4].ChargeW == 0.0f && S.Blocks[iBat4].ChargeWh == 100.0f,
				TEXT("f4 disabled battery does not participate: no discharge, no charge, ChargeWh preserved, consumer unpowered"));
			Check(Near(S.StoredWh, 100.0f, 0.01f) && Near(S.CapacityWh, BigCap, 0.01f),
				TEXT("f5 disabled battery still counts in StoredWh/CapacityWh (stored energy is not lost)"));

			// f6: disabled battery does not charge.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat6 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			S.Blocks[iBat6].bEnabled = false;
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			Check(S.Blocks[iBat6].ChargeW == 0.0f && S.Blocks[iBat6].ChargeWh == 0.0f && S.TotalChargeW == 0.0f && Near(S.TotalGenW, Peak, 0.05f),
				TEXT("f6 disabled battery ignores solar surplus: ChargeW == 0, ChargeWh == 0; solar still produces"));
		}

		// =========================================================================================== (g) Auto mode
		{
			// g1/g2: Auto with Gen*eff > demand -> load first, surplus charges.
			FExoStructure S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(3, 0, 0));
			S.Blocks[iBat].BatteryMode = EExoBatteryMode::Auto;
			S.Blocks[iRef].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			const float Surplus = Peak * Eff - UseRef;
			const float ExpC = FMath::Min3(Surplus, BigChg, BigCap * H);
			Check(S.Blocks[iRef].bPowered && Near(S.Blocks[iBat].ChargeW, ExpC, 0.05f) && S.Blocks[iBat].DischargeW == 0.0f && Near(S.Blocks[iBat].ChargeW, Surplus, 0.05f),
				TEXT("g1 Auto battery with Gen*0.98 > demand: refiner served first, surplus 490 - 40 = 450 W charges the battery"));
			Check(NearWh(S.Blocks[iBat].ChargeWh, ExpC / H, 2e-4f) && Near(S.TotalChargeW, ExpC, 0.05f) && Near(S.TotalUseW, UseRef, 0.01f),
				TEXT("g2 Auto charge state: ChargeWh == 450/3600 Wh, TotalUseW == 40 W, TotalChargeW == 450 W"));

			// g3: Auto at night -> discharges to cover deficit.
			S = MakeTestStructure();
			const int32 iBat3 = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(0, 0, 0));
			const int32 iRef3 = AddBlockRaw(S, DefId_Refiner, FIntVector(1, 0, 0));
			S.Blocks[iBat3].ChargeWh = 100.0f;
			S.Blocks[iBat3].BatteryMode = EExoBatteryMode::Auto;
			S.Blocks[iRef3].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(0.0f), 1.0f);
			const float ExpD = FMath::Min3(UseRef, BigDis, 100.0f * H);
			Check(S.Blocks[iRef3].bPowered && Near(S.Blocks[iBat3].DischargeW, ExpD, 0.01f) && S.Blocks[iBat3].ChargeW == 0.0f
					&& NearWh(S.Blocks[iBat3].ChargeWh, 100.0f - ExpD / H, 2e-4f),
				TEXT("g3 Auto battery at night (Gen == 0): discharges 40 W, refiner powered, ChargeWh decreases by 40/3600 Wh"));
		}

		// =========================================================================================== (h) not requesting
		{
			FExoStructure S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(2, 0, 0));
			S.Blocks[iRef].bRequestPower = false;
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			Check(!S.Blocks[iRef].bPowered && S.Blocks[iRef].InPowerW == 0.0f && S.TotalUseW == 0.0f && Near(S.TotalGenW, Peak, 0.05f),
				TEXT("h1 consumer with bRequestPower == false draws 0 W (bPowered false, InPowerW == 0, TotalUseW == 0)"));

			const int32 iBat = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(4, 0, 0));
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			const float ExpC = FMath::Min3(Peak * Eff, BigChg, BigCap * H);
			Check(!S.Blocks[iRef].bPowered && S.Blocks[iRef].InPowerW == 0.0f && Near(S.Blocks[iBat].ChargeW, ExpC, 0.05f)
					&& Near(S.Blocks[iBat].ChargeW, Peak * Eff, 0.05f) && S.TotalUseW == 0.0f,
				TEXT("h2 non-requesting consumer: full 490 W solar surplus goes to battery charging"));

			// h3: disabled consumer that still has bRequestPower=true draws nothing.
			FExoStructure S2 = MakeTestStructure();
			AddBlockRaw(S2, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iRef3 = AddBlockRaw(S2, DefId_Refiner, FIntVector(2, 0, 0));
			const int32 iBat3 = AddBlockRaw(S2, DefId_BatteryLarge, FIntVector(4, 0, 0));
			S2.Blocks[iRef3].bRequestPower = true;
			S2.Blocks[iRef3].bEnabled = false;
			RebuildComponents(S2);
			TickStructure(S2, UpEnv(1.0f), 1.0f);
			Check(!S2.Blocks[iRef3].bPowered && S2.Blocks[iRef3].InPowerW == 0.0f && S2.TotalUseW == 0.0f && Near(S2.Blocks[iBat3].ChargeW, ExpC, 0.05f),
				TEXT("h3 disabled consumer (bEnabled=false, bRequestPower=true) draws 0 W; surplus charges battery"));
		}

		// =========================================================================================== (i) disabled solar
		{
			FExoStructure S = MakeTestStructure();
			const int32 iSolar = AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(2, 0, 0));
			S.Blocks[iSolar].bEnabled = false;
			S.Blocks[iRef].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			Check(S.Blocks[iSolar].OutPowerW == 0.0f && S.TotalGenW == 0.0f && !S.Blocks[iRef].bPowered && S.Blocks[iRef].InPowerW == 0.0f,
				TEXT("i1 disabled solar produces 0 W: consumer unpowered, TotalGenW == 0"));

			FExoStructure S2 = MakeTestStructure();
			const int32 iSolar2 = AddBlockRaw(S2, DefId_Solar, FIntVector(0, 0, 0), 99);
			const int32 iRef2 = AddBlockRaw(S2, DefId_Refiner, FIntVector(2, 0, 0));
			S2.Blocks[iRef2].bRequestPower = true;
			RebuildComponents(S2);
			TickStructure(S2, UpEnv(1.0f), 1.0f);
			Check(S2.Blocks[iSolar2].PowerComponent == -1 && S2.Blocks[iSolar2].OutPowerW == 0.0f && S2.TotalGenW == 0.0f && !S2.Blocks[iRef2].bPowered,
				TEXT("i2 incomplete solar (Progress 99): PowerComponent == -1, OutPowerW == 0, consumer unpowered"));

			S.Blocks[iSolar].bEnabled = true;
			TickStructure(S, UpEnv(1.0f), 1.0f);
			Check(Near(S.Blocks[iSolar].OutPowerW, Peak, 0.05f) && S.Blocks[iRef].bPowered && Near(S.Blocks[iRef].InPowerW, UseRef, 0.01f),
				TEXT("i3 re-enabled solar resumes production and powers the refiner on the next tick"));
		}

		// =========================================================================================== (j) line loss
		{
			const int32 AsmWidth = FootprintX(DefId_Assembler);
			const int32 RefWidth = FootprintX(DefId_Refiner);

			// j1/j2: 8 assemblers = 480 W <= 490 W delivered from a 500 W panel -> all served.
			FExoStructure S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			int32 X = 2;
			TArray<int32> Asms;
			for (int32 i = 0; i < 8; ++i)
			{
				Asms.Add(AddBlockRaw(S, DefId_Assembler, FIntVector(X, 0, 0)));
				X += AsmWidth;
			}
			for (int32 Idx : Asms)
			{
				S.Blocks[Idx].bRequestPower = true;
			}
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 0.5f);
			int32 Served = 0;
			for (int32 Idx : Asms)
			{
				Served += S.Blocks[Idx].bPowered ? 1 : 0;
			}
			Check(Served == 8 && Near(S.TotalUseW, 8.0f * UseAsm, 0.05f) && Near(S.TotalUseW, 480.0f, 0.05f) && Near(S.TotalGenW, Peak, 0.05f),
				TEXT("j1 line loss: 500 W solar delivers 490 W -> 8 assemblers (480 W) all served, TotalUseW == 480 W"));
			Check(Near(S.BalanceW, Peak - 8.0f * UseAsm, 0.05f) && Near(S.BalanceW, 20.0f, 0.05f),
				TEXT("j2 BalanceW == TotalGenW - TotalUseW == 20 W (10 W line loss + 10 W curtailment)"));

			// j3/j4: 7 assemblers + 2 refiners = 500 W demand > 490 W available -> last refiner unserved.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			X = 2;
			TArray<int32> Servable;
			for (int32 i = 0; i < 7; ++i)
			{
				const int32 Idx = AddBlockRaw(S, DefId_Assembler, FIntVector(X, 0, 0));
				X += AsmWidth;
				S.Blocks[Idx].bRequestPower = true;
				Servable.Add(Idx);
			}
			const int32 R1 = AddBlockRaw(S, DefId_Refiner, FIntVector(X, 0, 0));
			X += RefWidth;
			const int32 R2 = AddBlockRaw(S, DefId_Refiner, FIntVector(X, 0, 0));
			X += RefWidth;
			S.Blocks[R1].bRequestPower = true;
			S.Blocks[R2].bRequestPower = true;
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 0.5f);
			int32 ServedJ3 = 0;
			for (int32 Idx : Servable)
			{
				ServedJ3 += S.Blocks[Idx].bPowered ? 1 : 0;
			}
			Check(ServedJ3 == 7 && S.Blocks[R1].bPowered && !S.Blocks[R2].bPowered && Near(S.TotalUseW, 7.0f * UseAsm + UseRef, 0.05f)
					&& S.TotalUseW <= Peak * Eff + 0.01f,
				TEXT("j3 line loss: 500 W demand vs 490 W available -> 7 assemblers + first refiner served (460 W), last refiner unserved"));
			Check(!S.Blocks[R2].bPowered && S.Blocks[R2].InPowerW == 0.0f && Near(S.Blocks[R1].InPowerW, UseRef, 0.01f),
				TEXT("j4 unserved consumer gets bPowered == false and InPowerW == 0 (all-or-nothing, not partial)"));

			// j5: 9 assemblers = 540 W -> 8 served, 9th unserved.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			X = 2;
			Asms.Reset();
			for (int32 i = 0; i < 9; ++i)
			{
				Asms.Add(AddBlockRaw(S, DefId_Assembler, FIntVector(X, 0, 0)));
				X += AsmWidth;
			}
			for (int32 Idx : Asms)
			{
				S.Blocks[Idx].bRequestPower = true;
			}
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 0.5f);
			int32 ServedJ5 = 0;
			for (int32 i = 0; i < Asms.Num(); ++i)
			{
				ServedJ5 += S.Blocks[Asms[i]].bPowered ? 1 : 0;
			}
			Check(ServedJ5 == 8 && S.Blocks[Asms[7]].bPowered && !S.Blocks[Asms[8]].bPowered && Near(S.TotalUseW, 8.0f * UseAsm, 0.05f),
				TEXT("j5 deficit without batteries: first 8 assemblers served (480 W), 9th unserved (remaining 10 W < 60 W)"));

			// j6: line loss also applies to charging.
			S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iBat = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(2, 0, 0));
			RebuildComponents(S);
			TickStructure(S, UpEnv(1.0f), 1.0f);
			Check(Near(S.Blocks[iBat].ChargeW, Peak * 0.98f, 0.05f) && Near(S.Blocks[iBat].ChargeW, 490.0f, 0.05f),
				TEXT("j6 line loss applies to charging: ChargeW == PowerPeakW * (1 - LineLoss) == 490 W"));
		}

		// =========================================================================================== (k) totals consistency
		{
			FExoStructure S = MakeTestStructure();
			AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			AddBlockRaw(S, DefId_Solar, FIntVector(2, 0, 0));
			const int32 iBig = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(4, 0, 0));
			const int32 iSmall = AddBlockRaw(S, DefId_BatterySmall, FIntVector(5, 0, 0));
			const int32 iRef = AddBlockRaw(S, DefId_Refiner, FIntVector(6, 0, 0));
			const int32 iAsm = AddBlockRaw(S, DefId_Assembler, FIntVector(8, 0, 0));
			const int32 iRefOff = AddBlockRaw(S, DefId_Refiner, FIntVector(10, 0, 0));
			S.Blocks[iBig].ChargeWh = 500.0f;
			S.Blocks[iSmall].ChargeWh = 50.0f;
			S.Blocks[iRef].bRequestPower = true;
			S.Blocks[iAsm].bRequestPower = true;
			S.Blocks[iRefOff].bRequestPower = true;
			S.Blocks[iRefOff].bEnabled = false;
			RebuildComponents(S);

			const FExoPowerEnv E = MakeEnv(FVector(0.5, 0.0, 0.8).GetSafeNormal(), 0.75f);
			const float Dt = 0.5f;
			TickStructure(S, E, Dt);

			float SumGen = 0.0f, SumUse = 0.0f, SumChg = 0.0f, SumDis = 0.0f, SumStored = 0.0f, SumCap = 0.0f;
			bool bAllFiniteNonNeg = true;
			for (int32 i = 0; i < S.Blocks.Num(); ++i)
			{
				const FExoBlockInstance& B = S.Blocks[i];
				SumGen += B.OutPowerW;
				SumUse += B.InPowerW;
				SumChg += B.ChargeW;
				SumDis += B.DischargeW;
				bAllFiniteNonNeg &= FMath::IsFinite(B.OutPowerW) && FMath::IsFinite(B.InPowerW) && FMath::IsFinite(B.ChargeW) && FMath::IsFinite(B.DischargeW) && FMath::IsFinite(B.ChargeWh)
					&& B.OutPowerW >= 0.0f && B.InPowerW >= 0.0f && B.ChargeW >= 0.0f && B.DischargeW >= 0.0f && B.ChargeWh >= -1e-5f;
				const FExoBlockDef* BDef = ExoBlocks::Find(B.DefId);
				if (BDef && B.IsComplete() && BDef->bStoresPower)
				{
					SumStored += B.ChargeWh;
					SumCap += BDef->PowerCapWh;
				}
			}
			Check(Near(S.TotalGenW, SumGen, 0.02f) && Near(S.TotalUseW, SumUse, 0.02f) && Near(S.TotalChargeW, SumChg, 0.02f) && Near(S.TotalDischargeW, SumDis, 0.02f),
				TEXT("k1 structure totals equal per-block sums (TotalGenW/TotalUseW/TotalChargeW/TotalDischargeW)"));
			Check(Near(S.StoredWh, SumStored, 0.005f) && Near(S.CapacityWh, SumCap, 0.02f) && Near(S.CapacityWh, BigCap + SmallCap, 0.02f),
				TEXT("k2 StoredWh and CapacityWh equal the sum over complete batteries (battery_large + battery_small)"));
			Check(Near(S.BalanceW, S.TotalGenW - S.TotalUseW - S.TotalChargeW + S.TotalDischargeW, 0.02f),
				TEXT("k3 BalanceW == TotalGenW - TotalUseW - TotalChargeW + TotalDischargeW"));
			const float ExpectedStored = 550.0f + (SumChg - SumDis) * Dt / H;
			Check(Near(S.StoredWh, ExpectedStored, 0.005f) && bAllFiniteNonNeg,
				TEXT("k4 energy conservation: StoredWh == 550 Wh + (TotalChargeW - TotalDischargeW)*Dt/3600; all flows finite and non-negative"));
			Check(!S.Blocks[iRefOff].bPowered && S.Blocks[iRefOff].InPowerW == 0.0f && S.Blocks[iRefOff].OutPowerW == 0.0f && S.Blocks[iRefOff].ChargeW == 0.0f
					&& S.Blocks[iRefOff].DischargeW == 0.0f,
				TEXT("k5 disabled functional block inside mixed structure has zero flows and bPowered == false"));
		}

		// =========================================================================================== (l) isolation & clamping
		{
			FExoStructure S = MakeTestStructure();
			const int32 iSolar = AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			const int32 iRefA = AddBlockRaw(S, DefId_Refiner, FIntVector(2, 0, 0));
			const int32 iRefB = AddBlockRaw(S, DefId_Refiner, FIntVector(20, 0, 0));
			S.Blocks[iRefA].bRequestPower = true;
			S.Blocks[iRefB].bRequestPower = true;
			RebuildComponents(S);
			Check(S.Blocks[iRefA].PowerComponent == S.Blocks[iSolar].PowerComponent && S.Blocks[iRefB].PowerComponent >= 0
					&& S.Blocks[iRefB].PowerComponent != S.Blocks[iRefA].PowerComponent,
				TEXT("l1 disconnected groups get distinct PowerComponents (solar+refiner vs isolated refiner)"));
			TickStructure(S, UpEnv(1.0f), 0.5f);
			Check(S.Blocks[iRefA].bPowered && !S.Blocks[iRefB].bPowered && Near(S.TotalUseW, UseRef, 0.01f),
				TEXT("l2 components balance independently: powered component serves its refiner, disconnected refiner stays unpowered"));

			// l3/l4: ChargeWh clamped to [0, Cap] even without generation/load.
			FExoStructure S2 = MakeTestStructure();
			const int32 iBat = AddBlockRaw(S2, DefId_BatteryLarge, FIntVector(0, 0, 0));
			S2.Blocks[iBat].ChargeWh = BigCap + 50.0f;
			RebuildComponents(S2);
			TickStructure(S2, UpEnv(0.0f), 0.5f);
			Check(Near(S2.Blocks[iBat].ChargeWh, BigCap, 1e-3f) && Near(S2.StoredWh, BigCap, 0.01f) && S2.Blocks[iBat].ChargeW == 0.0f && S2.Blocks[iBat].DischargeW == 0.0f,
				TEXT("l3 battery ChargeWh clamped to [0, PowerCapWh]; battery-only component has zero flows"));
			S2.Blocks[iBat].ChargeWh = -25.0f;
			TickStructure(S2, UpEnv(0.0f), 0.5f);
			Check(S2.Blocks[iBat].ChargeWh == 0.0f && S2.StoredWh == 0.0f,
				TEXT("l4 negative ChargeWh clamped to 0, StoredWh == 0"));
		}

		// =========================================================================================== (m) Stage 5.8 wind turbine model
		{
			const FExoBlockDef* WindDef = ExoBlocks::Find(FName(TEXT("wind_turbine_small")));
			const FString WantRotorMesh = TEXT("/Game/Construction/Meshes/SM_Con_wind_turbine_rotor.SM_Con_wind_turbine_rotor");
			if (!WindDef || WindDef->Family != EExoBlockFamily::WindTurbine || !WindDef->bGeneratesPower || WindDef->PowerPeakW != 450.0f
				|| WindDef->RotorMeshPath != WantRotorMesh || !WindDef->RotorOffsetCm.Equals(FVector(85.0, 50.0, 185.0), 0.001)
				|| !WindDef->RotorAxis.Equals(FVector(1.0, 0.0, 0.0), 0.001) || !FMath::IsNearlyEqual(WindDef->RotorMaxRadPerSec, 9.0f, 0.001f))
			{
				Check(false, TEXT("m0 wind_turbine_small def missing or rotor/power contract mismatch"));
			}
			else
			{
				const float PeakWind = WindDef->PowerPeakW; // 450 W
				const float HubHeightAtOrigin = WindDef->RotorOffsetCm.Z; // 185 cm above the fallback ground (structure origin Z)
				const float MaxOut = PeakWind * (1.0f - LineLoss); // 441 W at rated hub wind

				// --- curve: cut-in 2.5, cubic, rated 10.5, smooth cut-out 22 -> 25
				const float Curve6 = static_cast<float>(FMath::Pow((6.0f - WindCutInMps) / (WindRatedMps - WindCutInMps), 3.0));
				const bool bCurveOk = WindCurve(2.0f) == 0.0f && WindCurve(2.5f) == 0.0f && WindCurve(0.0f) == 0.0f && WindCurve(-3.0f) == 0.0f
					&& Near(WindCurve(6.0f), Curve6, 0.0005f) && Curve6 > 0.08f && Curve6 < 0.09f
					&& Near(WindCurve(10.5f), 1.0f, 0.001f) && Near(WindCurve(11.0f), 1.0f, 0.001f) && Near(WindCurve(21.0f), 1.0f, 0.001f)
					&& WindCurve(24.0f) > 0.0f && WindCurve(24.0f) < 0.5f && WindCurve(25.0f) == 0.0f && WindCurve(26.0f) == 0.0f;
				Check(bCurveOk, TEXT("m1 wind curve: cut-in 2.5 m/s (0 below), cubic ((v-2.5)/8.0)^3 (6 m/s -> 0.0837), rated 1.0 from 10.5 m/s, smooth cut-out 22->25 (24 m/s ~0.26), 0 at >= 25 m/s"));

				// --- shear: v(hub) = v_ref * (h / 10 m)^0.143
				const float Shear2 = ExoPowerGen::WindShearFactor(200.0f);
				const bool bHeightOk = Near(WindHeightFactor(1000.0f), 1.0f, 0.0001f)
					&& Near(Shear2, FMath::Pow(0.2f, 0.143f), 0.0002f) && Shear2 > 0.79f && Shear2 < 0.80f
					&& Near(WindHeightFactor(4200.0f), FMath::Pow(4.2f, 0.143f), 0.0002f)
					&& WindHeightFactor(4200.0f) > 1.2f
					&& Near(WindHeightFactor(100000.0f), 1.5f, 0.0001f)
					&& Near(WindHeightFactor(-3000.0f), 0.55f, 0.0001f);
				Check(bHeightOk, TEXT("m2 wind shear: 10 m -> 1.0, 2 m -> 0.794, 42 m -> 1.226, clamped to [0.55, 1.50]"));

				// --- single turbine at origin (hub 185 cm above origin ground): 6 m/s at 10 m -> hub 4.77 m/s
				FExoStructure S = MakeTestStructure();
				FExoPowerEnv WindEnv = UpEnv(1.0f);
				WindEnv.WindSpeedMps = 6.0f;
				const int32 iW = AddBlockRaw(S, TEXT("wind_turbine_small"), FIntVector(0, 0, 0));
				RebuildComponents(S);
				TickStructure(S, WindEnv, 0.5f);
				const float Exp185 = WindTurbineOutputW(*WindDef, HubHeightAtOrigin, 6.0f, true);
				const float VHub6 = 6.0f * ExoPowerGen::WindShearFactor(HubHeightAtOrigin);
				Check(Near(S.Blocks[iW].OutPowerW, Exp185, 0.02f) && Near(S.Blocks[iW].OutPowerW, PeakWind * WindCurve(VHub6) * 0.98f, 0.02f)
						&& S.Blocks[iW].OutPowerW > 0.5f && S.Blocks[iW].OutPowerW < 30.0f
						&& Near(S.TotalGenW, S.Blocks[iW].OutPowerW, 0.02f) && S.TotalUseW == 0.0f && !S.Blocks[iW].bPowered,
					TEXT("m3 wind turbine at origin (hub 1.85 m above ground): 6 m/s at 10 m -> hub 4.77 m/s -> 450 * curve(4.77) * 0.98 (~14 W), counted in TotalGenW, consumes nothing"));

				// --- hub height above ground: raising the structure (or lowering the terrain) increases output
				S.OriginCm = FVector(0.0, 0.0, 4015.0); // hub Z = 4200 cm, fallback ground = origin Z -> 42 m... use GroundZAt = 0 to make 42 m real
				WindEnv.GroundZAt = [](float, float, float& OutZ) { OutZ = 0.0f; return true; };
				TickStructure(S, WindEnv, 0.5f);
				const float OutAt42m = S.Blocks[iW].OutPowerW;
				S.OriginCm = FVector(0.0, 0.0, 0.0);
				TickStructure(S, WindEnv, 0.5f);
				const float OutAt185cm = S.Blocks[iW].OutPowerW;
				Check(OutAt42m > OutAt185cm * 4.0f && OutAt42m < MaxOut && Near(OutAt42m, WindTurbineOutputW(*WindDef, 4200.0f, 6.0f, true), 0.05f)
						&& Near(OutAt185cm, Exp185, 0.02f),
					TEXT("m4 wind shear: same 6 m/s at 10 m gives > 4x more power at a 42 m hub (shear 1.226, hub 7.36 m/s, ~99 W) than at 1.85 m (shear 0.786, hub 4.71 m/s, ~9 W); equals the pure-math output"));

				WindEnv.GroundZAt = [](float, float, float& OutZ) { OutZ = 1000.0f; return true; };
				S.OriginCm = FVector(0.0, 0.0, 1100.0); // hub Z = 1285, ground 1000 -> hub height 285 cm
				TickStructure(S, WindEnv, 0.5f);
				Check(Near(S.Blocks[iW].OutPowerW, WindTurbineOutputW(*WindDef, 285.0f, 6.0f, true), 0.02f) && S.Blocks[iW].OutPowerW > OutAt185cm,
					TEXT("m5 wind hub height is measured above sampled terrain (GroundZAt): hub at Z 1285 over ground 1000 -> 2.85 m hub height -> matches the pure-math output for 285 cm"));
				WindEnv.GroundZAt = nullptr;
				S.OriginCm = FVector::ZeroVector;

				// --- rated / cut-in / cut-out through the full power tick (reference speed chosen for hub 11 m/s)
				const float RefRated = 11.0f / ExoPowerGen::WindShearFactor(HubHeightAtOrigin);
				WindEnv.WindSpeedMps = RefRated;
				TickStructure(S, WindEnv, 0.5f);
				const bool bRated = Near(S.Blocks[iW].OutPowerW, MaxOut, 0.02f) && Near(S.Blocks[iW].OutPowerW, 441.0f, 0.02f);
				WindEnv.WindSpeedMps = 2.0f;
				TickStructure(S, WindEnv, 0.5f);
				const bool bBelowCutIn = S.Blocks[iW].OutPowerW == 0.0f && S.TotalGenW == 0.0f;
				WindEnv.WindSpeedMps = 26.0f / ExoPowerGen::WindShearFactor(HubHeightAtOrigin);
				TickStructure(S, WindEnv, 0.5f);
				const bool bCutOut = S.Blocks[iW].OutPowerW == 0.0f && S.TotalGenW == 0.0f;
				Check(bRated && bBelowCutIn && bCutOut,
					TEXT("m6 wind turbine: hub 11 m/s (ref ~13.85 m/s at 10 m) -> 441 W net; 2 m/s ref below cut-in -> 0 W; hub 26 m/s above cut-out -> 0 W"));

				WindEnv.WindSpeedMps = RefRated;
				S.Blocks[iW].bEnabled = false;
				TickStructure(S, WindEnv, 0.5f);
				const bool bDisabled = S.Blocks[iW].OutPowerW == 0.0f && S.TotalGenW == 0.0f;
				S.Blocks[iW].bEnabled = true;
				S.Blocks[iW].Progress = 99;
				RebuildComponents(S);
				TickStructure(S, WindEnv, 0.5f);
				const bool bIncomplete = S.Blocks[iW].PowerComponent == -1 && S.Blocks[iW].OutPowerW == 0.0f && S.TotalGenW == 0.0f;
				Check(bDisabled && bIncomplete, TEXT("m7 wind turbine disabled -> 0 W; incomplete (Progress 99) -> 0 W, no component, TotalGenW == 0"));

				// --- totals with solar + wind (rated) + battery + consumer: wind net delivered (no double line loss)
				FExoStructure T = MakeTestStructure();
				const int32 iSun = AddBlockRaw(T, DefId_Solar, FIntVector(0, 0, 0));
				const int32 iWind = AddBlockRaw(T, TEXT("wind_turbine_small"), FIntVector(2, 0, 0));
				const int32 iBat = AddBlockRaw(T, DefId_BatteryLarge, FIntVector(3, 0, 0));
				const int32 iBat2 = AddBlockRaw(T, DefId_BatteryLarge, FIntVector(4, 0, 0));
				const int32 iRef = AddBlockRaw(T, DefId_Refiner, FIntVector(5, 0, 0));
				T.Blocks[iRef].bRequestPower = true;
				FExoPowerEnv Env2 = UpEnv(1.0f);
				Env2.WindSpeedMps = RefRated;
				RebuildComponents(T);
				TickStructure(T, Env2, 1.0f);
				const float WindOut = T.Blocks[iWind].OutPowerW;
				const float SolarOut = T.Blocks[iSun].OutPowerW;
				const float Avail = SolarOut * (1.0f - LineLoss) + WindOut; // solar gross*0.98 + wind (already net)
				const float Surplus = Avail - UseRef;
				Check(Near(WindOut, MaxOut, 0.05f) && Near(SolarOut, Peak, 0.05f)
						&& Near(T.TotalGenW, Peak + MaxOut, 0.1f) && Near(T.TotalGenW, 941.0f, 0.1f)
						&& T.Blocks[iRef].bPowered && Near(T.Blocks[iRef].InPowerW, UseRef, 0.01f) && Near(T.TotalUseW, UseRef, 0.01f),
					TEXT("m8 totals: solar 500 W + wind 441 W (net, rated hub wind) -> TotalGenW == 941 W; refiner 40 W served"));
				Check(Near(Surplus, 891.0f, 0.1f) && Near(T.Blocks[iBat].ChargeW, 500.0f, 0.05f) && Near(T.Blocks[iBat2].ChargeW, 391.0f, 0.1f)
						&& Near(T.TotalChargeW, 891.0f, 0.1f),
					TEXT("m9 wind net output is delivered once: available == 500*0.98 + 441 == 931 W; two batteries charge 500 + 391 == 891 W (no double line loss)"));

				// --- advanced assembler demand = Def.PowerUseW 120 W (RequestedPowerW override ignored)
				const FExoBlockDef* AdvDef = ExoBlocks::Find(FName(TEXT("assembler_advanced")));
				if (AdvDef && AdvDef->bConsumesPower && AdvDef->PowerUseW == 120.0f)
				{
					FExoStructure A = MakeTestStructure();
					const int32 Adv = AddBlockRaw(A, TEXT("assembler_advanced"), FIntVector(0, 0, 0));
					const int32 Sun = AddBlockRaw(A, DefId_Solar, FIntVector(2, 0, 0));
					const int32 Bat = AddBlockRaw(A, DefId_BatteryLarge, FIntVector(4, 0, 0));
					A.Blocks[Adv].bRequestPower = true;
					A.Blocks[Adv].RequestedPowerW = 50.0f; // recipe power: informational only
					RebuildComponents(A);
					TickStructure(A, UpEnv(1.0f), 1.0f);
					const bool bDemand120 = A.Blocks[Adv].bPowered && Near(A.Blocks[Adv].InPowerW, 120.0f, 0.01f)
						&& Near(A.TotalUseW, 120.0f, 0.01f) && Near(A.Blocks[Bat].ChargeW, 490.0f - 120.0f, 0.05f);
					// 3 advanced assemblers (360 W) + 2 regular (120 W) = 480 W <= 490 W all served
					FExoStructure A2 = MakeTestStructure();
					AddBlockRaw(A2, DefId_Solar, FIntVector(0, 0, 0));
					TArray<int32> Machines;
					int32 X = 2;
					for (int32 i = 0; i < 3; ++i)
					{
						Machines.Add(AddBlockRaw(A2, TEXT("assembler_advanced"), FIntVector(X, 0, 0)));
						X += 2;
					}
					for (int32 i = 0; i < 2; ++i)
					{
						Machines.Add(AddBlockRaw(A2, DefId_Assembler, FIntVector(X, 0, 0)));
						X += 2;
					}
					for (const int32 Idx : Machines)
					{
						A2.Blocks[Idx].bRequestPower = true;
					}
					RebuildComponents(A2);
					TickStructure(A2, UpEnv(1.0f), 0.5f);
					int32 Served = 0;
					for (const int32 Idx : Machines)
					{
						Served += A2.Blocks[Idx].bPowered ? 1 : 0;
					}
					Check(bDemand120 && Served == 5 && Near(A2.TotalUseW, 480.0f, 0.05f),
						TEXT("m10 power demand: advanced assembler draws Def.PowerUseW 120 W (RequestedPowerW 50 ignored); 3 advanced + 2 regular == 480 W served by a 500 W solar panel"));
				}
				else
				{
					Check(false, TEXT("m10 power demand: assembler_advanced def missing or PowerUseW != 120"));
				}
			}
		}

		// =========================================================================================== (n) Stage 5.8 solar physical model
		{
			FExoStructure S = MakeTestStructure();
			const int32 iSolar = AddBlockRaw(S, DefId_Solar, FIntVector(0, 0, 0));
			RebuildComponents(S);
			const FVector Up(0.0, 0.0, 1.0);
			const FVector LowSun = FVector(1.0, 0.0, 0.3).GetSafeNormal(); // ~17 deg elevation
			const FVector DawnSun = FVector(0.97, 0.0, 0.24).GetSafeNormal();

			// Low sun on a horizontal panel: attenuated direct + small diffuse.
			FExoPowerEnv Env = MakeEnv(LowSun, 1.0f);
			TickStructure(S, Env, 0.1f);
			const float HorizLow = S.Blocks[iSolar].OutPowerW;
			const float WantHorizLow = 500.0f * ExoPowerGen::SolarFactor(Up, LowSun, 1.0f, 0.0f);
			Check(Near(HorizLow, WantHorizLow, 0.05f) && HorizLow > 90.0f && HorizLow < 140.0f,
				TEXT("n1 solar low sun: 17 deg elevation on a horizontal panel -> direct cos(73)*Attn + diffuse == ~117 W (tick matches ExoPowerGen::SolarFactor)"));

			// The same panel tilted toward the sun catches it far better (orientation matters).
			S.Blocks[iSolar].LocalRot = FQuat::FindBetweenNormals(Up, LowSun);
			TickStructure(S, Env, 0.1f);
			const float TiltLow = S.Blocks[iSolar].OutPowerW;
			Check(TiltLow > HorizLow * 2.0f && TiltLow < Peak * 0.7f,
				TEXT("n2 solar tilt: panel tilted to face the 17 deg sun produces > 2x the horizontal panel (~300 W vs ~117 W)"));
			S.Blocks[iSolar].LocalRot = FQuat::Identity;

			// Dawn: low sun + reduced daylight -> low but non-zero.
			TickStructure(S, MakeEnv(DawnSun, 0.7f), 0.1f);
			const float DawnOut = S.Blocks[iSolar].OutPowerW;
			Check(DawnOut > 10.0f && DawnOut < 80.0f && DawnOut < HorizLow,
				TEXT("n3 solar dawn: 14 deg sun, Daylight 0.7 -> ~46 W (non-zero, well below midday and below the 17 deg clear case)"));

			// Overcast: direct cut by 75 %, diffuse boosted; still substantial non-zero output.
			TickStructure(S, MakeEnv(Up, 1.0f), 0.1f);
			const float ClearNoon = S.Blocks[iSolar].OutPowerW;
			FExoPowerEnv Overcast = UpEnv(1.0f);
			Overcast.CloudCover01 = 1.0f;
			TickStructure(S, Overcast, 0.1f);
			const float CloudOut = S.Blocks[iSolar].OutPowerW;
			Check(Near(ClearNoon, 500.0f, 0.05f) && Near(CloudOut, 500.0f * 0.37f, 0.05f) && CloudOut < ClearNoon,
				TEXT("n4 solar overcast: CloudCover01 = 1 at noon -> 0.88*0.25 + 0.12*1.25 == 0.37 -> 185 W (no longer linearly pegged to daylight)"));

			// Sun below the horizon: exactly 0 (no daylight).
			TickStructure(S, MakeEnv(FVector(0.0, 0.0, -1.0), 0.0f), 0.1f);
			Check(S.Blocks[iSolar].OutPowerW == 0.0f, TEXT("n5 solar night: sun below the horizon with Daylight 0 -> 0 W"));
		}

		// =========================================================================================== (o) Stage 5.8 hydro generator
		{
			const FExoBlockDef* HydroDef = ExoBlocks::Find(FName(TEXT("hydro_generator")));
			const FString WantMesh = TEXT("/Game/Construction/Meshes/SM_Con_hydro_generator.SM_Con_hydro_generator");
			const FString WantRotor = TEXT("/Game/Construction/Meshes/SM_Con_hydro_generator_rotor.SM_Con_hydro_generator_rotor");
			const bool bDefOk = HydroDef && HydroDef->Family == EExoBlockFamily::HydroTurbine && HydroDef->Category == EExoBlockCategory::Energy
				&& HydroDef->bFunctional && HydroDef->bConductive && HydroDef->bGeneratesPower && !HydroDef->bConsumesPower && !HydroDef->bStoresPower
				&& !HydroDef->bStoresItems && HydroDef->SizeCellsBig == FIntVector(5, 3, 3) && HydroDef->SizeCellsSmall == FIntVector(1, 1, 1)
				&& HydroDef->bBigGridOnly && HydroDef->PowerPeakW == 3000.0f
				&& HydroDef->RotorMeshPath == WantRotor && HydroDef->RotorOffsetCm.Equals(FVector(160.0, 150.0, 140.0), 0.01)
				&& HydroDef->RotorAxis.Equals(FVector(1.0, 0.0, 0.0), 0.001) && FMath::IsNearlyEqual(HydroDef->RotorMaxRadPerSec, 6.0f, 0.001f)
				&& HydroDef->MeshCompletePath == WantMesh
				&& HydroDef->MassKg * 1000.0f > HydroDef->BuoyancyVolumeCm3 && HydroDef->MassKg >= 2500.0f && HydroDef->MassKg <= 4000.0f
				&& HydroDef->IconId == FName(TEXT("block_hydro"))
				&& HydroDef->CostBig.Num() > 0 && HydroDef->CostSmall.Num() == 0;
			Check(bDefOk, TEXT("o0 hydro_generator def: HydroTurbine/Energy, 5x3x3 big cells (5 m along flow x 3 m x 3 m), big-grid only (no small cost), 3000 W peak, rotor SM_Con_hydro_generator_rotor at (160,150,140) axis +X 6 rad/s, mesh SM_Con_hydro_generator, heavy sinking block (3200 kg / 2.4 m3), icon block_hydro"));

			if (HydroDef)
			{
				const float PeakH = HydroDef->PowerPeakW; // 3000 W
				const float NetH = 1.0f - LineLoss;

				// Channel: block at cell (0,0,0) on the big grid -> X 0..500, Y 0..300, Z 0..300; centre (250,150,150).
				// Faces sampled at X = -60 (local -X, upstream) and X = 560 (local +X, downstream), Y in {45,150,255}.
				float ZUp = 350.0f, ZDown = 50.0f, CurSpeedCmS = 0.0f;
				auto ChannelWater = [&ZUp, &ZDown, &CurSpeedCmS](float X, float Y, float& OutSurfZ, float& OutSpeed)
				{
					OutSpeed = CurSpeedCmS;
					if (X < 250.0f)
					{
						OutSurfZ = ZUp;
						return true;
					}
					OutSurfZ = ZDown;
					return true;
				};

				FExoStructure S = MakeTestStructure();
				const int32 iHyd = AddBlockRaw(S, TEXT("hydro_generator"), FIntVector(0, 0, 0));
				RebuildComponents(S);
				FExoPowerEnv Env = UpEnv(1.0f);
				Env.Daylight01 = 0.0f; // night: isolate hydro
				Env.WaterColumnAt = ChannelWater;

				// 3 m head (350 vs 50 cm surfaces, block bottom 0): 3000 * (3/4)^1.5 = 1948.56 W gross -> *0.98 net
				TickStructure(S, Env, 0.5f);
				const float Exp3m = PeakH * FMath::Pow(3.0f / 4.0f, 1.5f) * NetH;
				Check(Near(S.Blocks[iHyd].OutPowerW, Exp3m, 0.2f) && Near(S.Blocks[iHyd].OutPowerW, 1909.59f, 0.2f)
						&& Near(S.TotalGenW, S.Blocks[iHyd].OutPowerW, 0.1f) && S.TotalUseW == 0.0f && !S.Blocks[iHyd].bPowered,
					TEXT("o1 hydro in a 3 m head channel: OutPowerW == 3000 * (3/4)^1.5 * 0.98 == 1909.6 W (net), counted in TotalGenW, consumes nothing"));

				// Battery charges from the hydro surplus (net delivered once).
				const int32 iBat = AddBlockRaw(S, DefId_BatteryLarge, FIntVector(5, 0, 0));
				RebuildComponents(S);
				TickStructure(S, Env, 1.0f);
				const float BigBatMaxCharge = ExoBlocks::Find(FName(DefId_BatteryLarge))->MaxChargeW; // 500 W
				const float WantHydroCharge = FMath::Min(Exp3m, BigBatMaxCharge);
				Check(Near(S.Blocks[iBat].ChargeW, WantHydroCharge, 0.3f) && Near(S.TotalChargeW, WantHydroCharge, 0.3f) && Near(S.Blocks[iBat].ChargeW, 500.0f, 0.1f)
						&& NearWh(S.Blocks[iBat].ChargeWh, WantHydroCharge / SecondsPerHour, 2e-4f) && S.Blocks[iBat].ChargeW < Exp3m,
					TEXT("o2 hydro surplus charges a battery_large: net 1909.6 W available, battery takes its 500 W charge cap (ChargeWh += 500/3600), no double line loss"));

				// Higher head -> more power, rated clamp at 4 m.
				ZUp = 450.0f; ZDown = 50.0f;
				TickStructure(S, Env, 1.0f);
				const float Out4m = S.Blocks[iHyd].OutPowerW;
				ZUp = 850.0f;
				TickStructure(S, Env, 1.0f);
				const float Out8m = S.Blocks[iHyd].OutPowerW;
				ZUp = 150.0f; ZDown = 50.0f;
				TickStructure(S, Env, 1.0f);
				const float Out1m = S.Blocks[iHyd].OutPowerW;
				Check(Near(Out4m, PeakH * NetH, 0.1f) && Near(Out8m, PeakH * NetH, 0.05f) && Near(Out1m, PeakH * 0.125f * NetH, 0.1f)
						&& Out1m < Exp3m && Exp3m < Out4m,
					TEXT("o3 hydro head curve: 1 m -> 367.5 W, 3 m -> 1909.6 W, 4 m -> rated 2940 W net, 8 m -> clamped at 2940 W; output grows with head"));

				// Swapped sides (higher water on the +X face) gives the same output.
				ZUp = 50.0f; ZDown = 450.0f;
				TickStructure(S, Env, 1.0f);
				Check(Near(S.Blocks[iHyd].OutPowerW, PeakH * NetH, 0.1f),
					TEXT("o4 hydro swapped faces: water 4.5 m on the +X face and 0.5 m on -X -> same rated 2940 W (uses |Z_a - Z_b|)"));

				// Dry downstream face -> no throughput -> 0 W.
				Env.WaterColumnAt = [&ZUp, &CurSpeedCmS](float X, float, float& OutSurfZ, float& OutSpeed)
				{
					if (X < 250.0f) { OutSurfZ = ZUp; OutSpeed = CurSpeedCmS; return true; }
					OutSpeed = 0.0f;
					return false;
				};
				ZUp = 450.0f; CurSpeedCmS = 200.0f;
				TickStructure(S, Env, 1.0f);
				const bool bDrySideZero = S.Blocks[iHyd].OutPowerW == 0.0f && S.TotalGenW == 0.0f;

				// No sampler (pure logic env) -> 0 W.
				FExoPowerEnv NoWater = UpEnv(0.0f);
				TickStructure(S, NoWater, 1.0f);
				const bool bNoSamplerZero = S.Blocks[iHyd].OutPowerW == 0.0f;

				// Flat river, no head, 3 m/s current: run-of-river kinetic term (clamped at rated).
				Env.WaterColumnAt = ChannelWater;
				ZUp = 250.0f; ZDown = 250.0f; CurSpeedCmS = 300.0f;
				TickStructure(S, Env, 1.0f);
				const float OutRapid = S.Blocks[iHyd].OutPowerW;

				// Still lake: equal levels, no current -> 0 W.
				CurSpeedCmS = 0.0f;
				TickStructure(S, Env, 1.0f);
				const float OutLake = S.Blocks[iHyd].OutPowerW;

				// Intake above water: surfaces 30 cm above the block bottom (< 50 cm min submergence) -> 0 W.
				ZUp = 30.0f; ZDown = 10.0f;
				TickStructure(S, Env, 1.0f);
				const float OutShallow = S.Blocks[iHyd].OutPowerW;

				Check(bDrySideZero && bNoSamplerZero && OutRapid > 1000.0f && OutRapid <= PeakH * NetH + 0.05f && OutLake == 0.0f && OutShallow == 0.0f,
					TEXT("o5 hydro gating: dry side -> 0 W; no water sampler -> 0 W; flat river 3 m/s (no head) -> 0.25*0.5*1000*0.9*27 = 3037 W clamped to 2940 W net; still lake -> 0 W; intake < 0.5 m submerged -> 0 W"));

				// Disabled hydro -> 0.
				ZUp = 450.0f; ZDown = 50.0f;
				TickStructure(S, Env, 1.0f);
				const float EnabledOut = S.Blocks[iHyd].OutPowerW;
				S.Blocks[iHyd].bEnabled = false;
				TickStructure(S, Env, 1.0f);
				Check(EnabledOut > 0.0f && S.Blocks[iHyd].OutPowerW == 0.0f && S.TotalGenW == 0.0f,
					TEXT("o6 disabled hydro generator produces 0 W (TotalGenW == 0)"));
				S.Blocks[iHyd].bEnabled = true;

				// Rotated block (local +X mapped to world +Y by yaw 90): sampling follows the rotated flow axis.
				S.Blocks[iHyd].LocalRot = FRotator(0.0f, 90.0f, 0.0f).Quaternion();
				auto RotatedChannel = [](float X, float Y, float& OutSurfZ, float& OutSpeed)
				{
					OutSpeed = 0.0f;
					if (Y < 150.0f) { OutSurfZ = 450.0f; return true; } // local -X face -> world Y = -160
					OutSurfZ = 50.0f;                                   // local +X face -> world Y = 460
					return true;
				};
				Env.WaterColumnAt = RotatedChannel;
				TickStructure(S, Env, 1.0f);
				Check(Near(S.Blocks[iHyd].OutPowerW, PeakH * NetH, 0.1f),
					TEXT("o7 hydro yaw 90 deg: flow axis local +X now points along world +Y, faces sampled at Y = -160 / 460 -> still 2940 W from the 4 m head"));
				S.Blocks[iHyd].LocalRot = FQuat::Identity;

				// SampleHydro directly: axis-aligned faces at 60 cm outside X 0..500, 3 columns inside width.
				Env.WaterColumnAt = [](float X, float Y, float& OutSurfZ, float& OutSpeed)
				{
					if (X > -100.0f && X < 0.0f) { OutSurfZ = 320.0f; OutSpeed = 120.0f; return true; }
					if (X > 500.0f && X < 600.0f) { OutSurfZ = 80.0f; OutSpeed = 60.0f; return true; }
					OutSurfZ = -999.0f; // the block body itself is dry (solid)
					OutSpeed = 0.0f;
					return true;
				};
				const ExoPowerGen::FHydroSample Hs = SampleHydro(S, S.Blocks[iHyd], *HydroDef, Env);
				Check(Hs.bUpstreamWet && Hs.bDownstreamWet && Near(Hs.UpstreamSurfaceZcm, 320.0f, 0.01f) && Near(Hs.DownstreamSurfaceZcm, 80.0f, 0.01f)
						&& Near(Hs.MaxFlowSpeedCmS, 120.0f, 0.01f) && Near(ExoPowerGen::HydroHeadM(Hs), 2.4f, 0.001f) && Near(Hs.BlockBottomZcm, 0.0f, 0.01f)
						&& Near(Hs.BlockWidthM, 3.0f, 0.001f),
					TEXT("o8 SampleHydro: probes 3 columns per face 60 cm outside the block along local +-X (never inside the solid body), reports upstream 320 cm / downstream 80 cm, head 2.4 m, max current 120 cm/s, bottom Z 0, width 3 m"));
			}
		}

		// =========================================================================================== (p) Stage 5.8 pure-math model suite
		ExoPowerGen::SelfTests(OutPass, OutFail);
	}
}
