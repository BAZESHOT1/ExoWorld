// Offline harness for ExoWaterSimCore.h (pure C++, no Unreal).
// Build (MSVC): call D:\BuildTools\devcmd.bat && cl /nologo /std:c++17 /EHsc /O2 /Fe:WaterHarness.exe WaterHarness.cpp
// Build (g++):   g++ -std=c++17 -O2 -o WaterHarness WaterHarness.cpp
#include "../../Source/ExoWorld/Water/ExoWaterSimCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

using namespace ExoWaterCore;

static int GFailures = 0;

#define CHECK(Cond, Fmt, ...) \
	do { if (!(Cond)) { ++GFailures; std::printf("  [FAIL] " Fmt "\n", ##__VA_ARGS__); } } while (0)

// ---------------------------------------------------------------------------
// Synthetic test world: terrain solidity + baseline hydrology as lambdas.
// ---------------------------------------------------------------------------
struct FTestWorld
{
	std::function<bool(int, int, int)> Solid;
	std::function<double(int, int, int)> Fill;      // baseline fill 0..1
	std::function<double(double, double)> Height;  // natural terrain height at column centre
	// Optional baseline water body description per 1 m cell column (cell coords), used by the
	// column vertical-range scan exactly like ExoHydrology::SampleColumn in the Unreal adapter.
	std::function<bool(int, int)> HasWaterAt;      // XY cell column contains baseline water
	std::function<double(int, int)> WaterSurfaceZ; // world cm
	std::function<double(int, int)> WaterBedZ;     // world cm
	std::function<bool(int, int, int)> Loaded;     // optional: false = chunk not loaded (provisional solid, no hydrology yet)
};

struct FHarnessHost : public IWaterHost
{
	const FTestWorld* World = nullptr;
	int32_t AboveCm = 200;
	int32_t BelowCm = 800;
	mutable long long TerrainQueries = 0;
	mutable long long BaselineQueries = 0;
	mutable long long RangeScans = 0;

	FCellTerrain QueryTerrain(int32_t X, int32_t Y, int32_t Z) const override
	{
		++TerrainQueries;
		FCellTerrain T;
		T.bLoaded = !World->Loaded || World->Loaded(X, Y, Z);
		T.bSolid = T.bLoaded ? (World->Solid ? World->Solid(X, Y, Z) : true) : true;
		if (!T.bSolid && T.bLoaded)
		{
			const double F = World->Fill ? std::clamp(World->Fill(X, Y, Z), 0.0, 1.0) : 0.0;
			T.BaselineVolCm3 = F * CellVolumeCm3;
			T.BodyType = F > 0.0 ? 2 : 0;
			T.RegionId = F > 0.0 ? 7 : 0;
		}
		return T;
	}
	double QueryBaselineVolCm3(int32_t X, int32_t Y, int32_t Z) const override
	{
		++BaselineQueries;
		const double F = World->Fill ? std::clamp(World->Fill(X, Y, Z), 0.0, 1.0) : 0.0;
		return F * CellVolumeCm3;
	}
	FColumnRange QueryColumnRange(double CentreXCm, double CentreYCm) const override
	{
		++RangeScans;
		const int32_t CX = FloorDiv32(static_cast<int32_t>(std::floor(CentreXCm / CellSizeCm)));
		const int32_t CY = FloorDiv32(static_cast<int32_t>(std::floor(CentreYCm / CellSizeCm)));
		bool bHasWater = false;
		double MaxSurface = -1.0e30;
		double MinBed = 1.0e30;
		if (World->HasWaterAt)
		{
			for (int32_t Ly = 0; Ly < ChunkCells; ++Ly)
			{
				for (int32_t Lx = 0; Lx < ChunkCells; ++Lx)
				{
					const int32_t X = CX * ChunkCells + Lx;
					const int32_t Y = CY * ChunkCells + Ly;
					if (!World->HasWaterAt(X, Y)) continue;
					const double S = World->WaterSurfaceZ ? World->WaterSurfaceZ(X, Y) : -1.0e9;
					double B = World->WaterBedZ ? World->WaterBedZ(X, Y) : S;
					B = std::min(B, S);
					bHasWater = true;
					MaxSurface = std::max(MaxSurface, S);
					MinBed = std::min(MinBed, B);
				}
			}
		}
		const double H = World->Height ? World->Height(CentreXCm, CentreYCm) : 0.0;
		return ComputeColumnRange(H, AboveCm, BelowCm, bHasWater, MaxSurface, MinBed);
	}
};

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static void SetupSim(FSimulation& Sim, FHarnessHost& Host, FTestWorld& World, int32_t Radius, int32_t FocusX = 0, int32_t FocusY = 0)
{
	Host.World = &World;
	Sim.Reset();
	Sim.Host = &Host;
	Sim.SetVerticalRange(Host.AboveCm, Host.BelowCm);
	Sim.UpdateActiveRegions(FocusX, FocusY, Radius);
	Sim.FlushAllPendingActivations();
}

static int32_t RunUntilSleep(FSimulation& Sim, int32_t MaxSteps, int32_t* OutSteps = nullptr)
{
	int32_t i = 0;
	for (; i < MaxSteps; ++i)
	{
		Sim.Step();
		bool bAnyAwake = false;
		for (const FColumn& C : Sim.Columns) { if (C.bValid && !C.bSleeping) { bAnyAwake = true; break; } }
		if (!bAnyAwake) break;
	}
	if (OutSteps) *OutSteps = (i < MaxSteps) ? (i + 1) : -1;
	return i;
}

static bool AllAsleep(const FSimulation& Sim)
{
	for (const FColumn& C : Sim.Columns) { if (C.bValid && !C.bSleeping) return false; }
	return !Sim.Columns.empty();
}

static double MaxAbsVolumeChange(const FSimulation& Sim)
{
	double M = 0.0;
	for (const FCell& C : Sim.Cells)
	{
		if (!C.bAlive) continue;
		M = std::max(M, std::fabs(C.Volume - static_cast<double>(C.StepStartVol)));
	}
	return M;
}

static std::vector<double> SnapshotVolumes(const FSimulation& Sim)
{
	std::vector<double> V;
	V.reserve(Sim.Cells.size());
	for (const FCell& C : Sim.Cells) V.push_back(C.bAlive ? C.Volume : -1.0);
	return V;
}

static bool SameVolumes(const std::vector<double>& A, const std::vector<double>& B)
{
	if (A.size() != B.size()) return false;
	for (size_t i = 0; i < A.size(); ++i) if (A[i] != B[i] && std::fabs(A[i] - B[i]) > 1e-12) return false;
	return true;
}

static double RelMassError(const FSimulation& Sim)
{
	const double Scale = std::max(1.0, std::max(Sim.Ledger.InflowCm3, Sim.Ledger.InitialVolumeCm3) + Sim.Ledger.OutflowCm3);
	return std::fabs(Sim.Ledger.GetError()) / Scale;
}

// ---------------------------------------------------------------------------
// Test 1: pit next to a stream fills from the boundary reservoir (Test 1 / Test 3)
//   Channel 12 x 13 cells at Z=0 (X 0..11, Y 2..14), walls solid, pit 3x3 at X 1..3, Y 3..5, Z -3..-1.
//   Baseline stream outside the active column at X=-2..-1 with surface 60 cm.
// ---------------------------------------------------------------------------
static void TestPitNextToStream()
{
	std::printf("\n=== Test 1: pit next to stream (boundary reservoir fills channel + pit) ===\n");
	FTestWorld W;
	W.Solid = [](int x, int y, int z)
	{
		const bool bChannel = (x >= 0 && x <= 11 && y >= 2 && y <= 14 && z == 0);
		const bool bPit = (x >= 1 && x <= 3 && y >= 3 && y <= 5 && z >= -3 && z <= -1);
		return !(bChannel || bPit);
	};
	W.Fill = [](int x, int y, int z)
	{
		if (x == -1 || x == -2) return std::clamp(0.6 - static_cast<double>(z), 0.0, 1.0); // surface 60 cm
		return 0.0;
	};
	FHarnessHost H;
	FSimulation Sim;
	SetupSim(Sim, H, W, 0);
	CHECK(Sim.Ledger.CurrentVolumeCm3 == 0.0, "initial current should be 0, got %f", Sim.Ledger.CurrentVolumeCm3);

	int32_t StepsToSleep = 0;
	RunUntilSleep(Sim, 20000, &StepsToSleep);
	std::printf("  asleep after %d steps; boundaryIn=%.3f m3 boundaryOut=%.6f m3 error=%.3e cm3 rel=%.2e\n",
		StepsToSleep, Sim.Ledger.BoundaryInflowCm3 / 1e6, Sim.Ledger.BoundaryOutflowCm3 / 1e6, Sim.Ledger.GetError(), RelMassError(Sim));

	const double Expected = (12.0 * 13.0 * 0.6 + 27.0) * 1e6; // channel at 60 cm + 27 full pit cells
	double MinChannel = 1e30, MaxChannel = -1e30;
	for (int x = 0; x <= 11; ++x)
		for (int y = 2; y <= 14; ++y)
		{
			const FCell* C = Sim.FindCellPtr(x, y, 0);
			CHECK(C != nullptr, "channel cell (%d,%d,0) missing", x, y);
			if (C) { MinChannel = std::min(MinChannel, C->Volume); MaxChannel = std::max(MaxChannel, C->Volume); }
		}
	double MinPit = 1e30, MaxPit = -1e30;
	for (int x = 1; x <= 3; ++x)
		for (int y = 3; y <= 5; ++y)
			for (int z = -3; z <= -1; ++z)
			{
				const FCell* C = Sim.FindCellPtr(x, y, z);
				CHECK(C != nullptr, "pit cell (%d,%d,%d) missing", x, y, z);
				if (C) { MinPit = std::min(MinPit, C->Volume); MaxPit = std::max(MaxPit, C->Volume); }
			}
	std::printf("  channel Z=0 volume min=%.1f max=%.1f (target 600000) -> surface %.3f..%.3f cm\n", MinChannel, MaxChannel, MinChannel / 10000.0, MaxChannel / 10000.0);
	std::printf("  pit     Z<0 volume min=%.1f max=%.1f (target 1000000)\n", MinPit, MaxPit);
	std::printf("  total live=%.3f m3 expected=%.3f m3 (diff %.3f cm3)\n", Sim.Ledger.CurrentVolumeCm3 / 1e6, Expected / 1e6, Sim.Ledger.CurrentVolumeCm3 - Expected);

	// Dead-band accuracy: every edge stops at |dh| < 0.05 cm, so a chain of N cells can sit up to
	// N * eps below the reservoir surface. Here the deepest chain is 14 cells -> <= ~0.7 cm.
	const double ChainEpsDrift = 20.0 * 0.05 * 10000.0; // 20 cells * 0.05 cm in cm^3
	CHECK(AllAsleep(Sim), "simulation did not go to sleep");
	CHECK(MinChannel > 600000.0 - ChainEpsDrift && MaxChannel <= 600000.0 + 1.0, "channel level not within dead-band of 60 cm");
	CHECK(MinPit > 999000.0 && MaxPit <= 1000000.0 + 1e-6, "pit not full");
	CHECK(std::fabs(Sim.Ledger.CurrentVolumeCm3 - Expected) < 1.5e6, "total volume off expected (%.1f)", Sim.Ledger.CurrentVolumeCm3 - Expected);
	CHECK(RelMassError(Sim) < 1e-9, "mass error too large: %.3e", RelMassError(Sim));
	CHECK(Sim.Ledger.BoundaryOutflowCm3 == 0.0, "unexpected boundary outflow");
	CHECK(Sim.Ledger.DebugInjectedCm3 == 0.0 && Sim.Ledger.DebugRemovedCm3 == 0.0, "unexpected debug inflow/outflow");
	std::printf("  ledger: initial=%.3f m3 inflow=%.3f m3 outflow=%.6f m3 current=%.3f m3 error=%.4e cm3\n",
		Sim.Ledger.InitialVolumeCm3 / 1e6, Sim.Ledger.InflowCm3 / 1e6, Sim.Ledger.OutflowCm3 / 1e6, Sim.Ledger.CurrentVolumeCm3 / 1e6, Sim.Ledger.GetError());

	// Frozen state check: further steps must not change anything.
	const std::vector<double> Before = SnapshotVolumes(Sim);
	for (int i = 0; i < 200; ++i) Sim.Step();
	CHECK(SameVolumes(Before, SnapshotVolumes(Sim)), "state changed after sleep");
}

// ---------------------------------------------------------------------------
// Test 1b: boundary outflow (cell drains to lower baseline surface)
// ---------------------------------------------------------------------------
static void TestBoundaryOutflow()
{
	std::printf("\n=== Test 1b: boundary outflow (high cell drains to lower reservoir) ===\n");
	FTestWorld W;
	W.Solid = [](int x, int y, int z)
	{
		if (x == 0 && y == 0 && z == 0) return false;
		return true;
	};
	W.Fill = [](int x, int y, int z)
	{
		if (x == -1) return std::clamp(0.3 - static_cast<double>(z), 0.0, 1.0); // reservoir surface 30 cm
		return 0.0;
	};
	FHarnessHost H;
	FSimulation Sim;
	SetupSim(Sim, H, W, 0);
	const double Added = Sim.InjectWater(50.0, 50.0, 50.0, 50.0, 1000000.0);
	std::printf("  injected=%.1f cm3\n", Added);
	const FCell* C = Sim.FindCellPtr(0, 0, 0);
	CHECK(C && std::fabs(C->Volume - 1e6) < 1e-6, "cell not filled by injection");
	// Zero gravity must not matter here: the outflow is lateral.
	Sim.Tuning.bGravity = true;
	int32_t Steps = 0;
	RunUntilSleep(Sim, 5000, &Steps);
	C = Sim.FindCellPtr(0, 0, 0);
	std::printf("  asleep after %d steps; final volume=%.2f cm3 (target 300000) boundaryOut=%.2f cm3 error=%.3e\n",
		Steps, C ? C->Volume : -1.0, Sim.Ledger.BoundaryOutflowCm3, Sim.Ledger.GetError());
	CHECK(C && std::fabs(C->Volume - 300000.0) < 600.0, "cell did not drain to 300000");
	CHECK(std::fabs(Sim.Ledger.BoundaryOutflowCm3 - 700000.0) < 600.0, "boundary outflow not 700000");
	CHECK(std::fabs(Sim.Ledger.DebugInjectedCm3 - 1000000.0) < 1e-6, "debug injected mismatch");
	CHECK(RelMassError(Sim) < 1e-12, "mass error too large: %.3e", RelMassError(Sim));
}

// ---------------------------------------------------------------------------
// Test 2: dam raises upstream, removing the barrier restores flow
// ---------------------------------------------------------------------------
static void TestDam()
{
	std::printf("\n=== Test 2: dam raises upstream level, barrier removal restores flow ===\n");
	FTestWorld W;
	W.Solid = [](int x, int y, int z)
	{
		return !(y == 5 && z == 0 && x >= 1 && x <= 8);
	};
	FHarnessHost H;
	FSimulation Sim;
	SetupSim(Sim, H, W, 0);

	std::vector<FCellKey> Changed;
	const int32_t Added = Sim.AddBarriers(550.0, 550.0, 50.0, 10.0, 0, Changed);
	CHECK(Added == 1 && Changed.size() == 1 && Changed[0] == MakeCellKey(5, 5, 0), "barrier not placed at (5,5,0)");
	CHECK(Sim.Barriers.size() == 1, "barrier map size");

	// Inject 2 m3 into two upstream cells (1,5,0) and (2,5,0) right away (1e6 per cell = cell capacity).
	double TotalInjected = 0.0;
	TotalInjected += Sim.InjectWater(150.0, 550.0, 50.0, 50.0, 1000000.0);
	TotalInjected += Sim.InjectWater(250.0, 550.0, 50.0, 50.0, 1000000.0);
	int32_t DamSteps = 0;
	RunUntilSleep(Sim, 20000, &DamSteps);
	std::printf("  water injected=%.0f cm3; asleep after %d steps\n", TotalInjected, DamSteps);
	CHECK(std::fabs(TotalInjected - 2000000.0) < 1e-6, "injection total not 2e6 (%.1f)", TotalInjected);
	auto Dump = [&](const char* Label)
	{
		std::printf("  %s:\n    ", Label);
		for (int x = 1; x <= 8; ++x)
		{
			const FCell* C = Sim.FindCellPtr(x, 5, 0);
			std::printf("x%d=%.0f%s", x, C ? C->Volume : -1.0, x == 8 ? "\n" : " ");
		}
	};
	Dump("after dam (expect x1..x4 ~ 500000, x5 barrier, x6..x8 = 0)");
	double MinUp = 1e30, MaxUp = -1e30;
	for (int x = 1; x <= 4; ++x) { const FCell* C = Sim.FindCellPtr(x, 5, 0); MinUp = std::min(MinUp, C->Volume); MaxUp = std::max(MaxUp, C->Volume); }
	CHECK(std::fabs(MinUp - 500000.0) < 2000.0 && std::fabs(MaxUp - 500000.0) < 2000.0, "upstream level not ~50 cm");
	CHECK(Sim.FindCellPtr(5, 5, 0)->Volume == 0.0, "barrier cell holds water");
	CHECK(Sim.FindCellPtr(6, 5, 0)->Volume == 0.0 && Sim.FindCellPtr(8, 5, 0)->Volume == 0.0, "water leaked through dam");
	CHECK(RelMassError(Sim) < 1e-9, "mass error after dam: %.3e", RelMassError(Sim));

	const int32_t Removed = Sim.RemoveBarriers(550.0, 550.0, 50.0, 10.0, Changed);
	CHECK(Removed == 1 && Changed.size() == 1, "barrier not removed");
	int32_t StepsAfterRemoval = 0;
	RunUntilSleep(Sim, 20000, &StepsAfterRemoval);
	Dump("after undam (expect x1..x8 ~ 250000)");
	MinUp = 1e30; MaxUp = -1e30;
	for (int x = 1; x <= 8; ++x) { const FCell* C = Sim.FindCellPtr(x, 5, 0); MinUp = std::min(MinUp, C->Volume); MaxUp = std::max(MaxUp, C->Volume); }
	std::printf("  asleep after %d steps post-undam; x1..x8 level %.2f..%.2f cm (was 50.0 cm behind the dam); error=%.3e\n",
		StepsAfterRemoval, MinUp / 10000.0, MaxUp / 10000.0, Sim.Ledger.GetError());
	CHECK(std::fabs(MinUp - 250000.0) < 2000.0 && std::fabs(MaxUp - 250000.0) < 2000.0, "post-undam level not ~25 cm");
	CHECK(std::fabs(Sim.Ledger.CurrentVolumeCm3 - 2000000.0) < 1e-3, "volume not conserved");
	CHECK(std::fabs(Sim.Ledger.DebugInjectedCm3 - 2000000.0) < 1e-3, "debug injected not 2e6");
	CHECK(RelMassError(Sim) < 1e-12, "mass error: %.3e", RelMassError(Sim));
}

// ---------------------------------------------------------------------------
// Test 3: long channel fed from the stream boundary (propagation / diversion)
// ---------------------------------------------------------------------------
static void TestLongChannel()
{
	std::printf("\n=== Test 3: 20-cell channel fed by stream boundary (convergence speed + final level) ===\n");
	FTestWorld W;
	W.Solid = [](int x, int y, int z)
	{
		return !(y == 5 && z == 0 && x >= 0 && x <= 19);
	};
	W.Fill = [](int x, int y, int z)
	{
		if (x == -1 && y == 5) return std::clamp(0.6 - static_cast<double>(z), 0.0, 1.0);
		return 0.0;
	};
	FHarnessHost H;
	FSimulation Sim;
	SetupSim(Sim, H, W, 0);
	int32_t Steps99 = -1;
	for (int i = 1; i <= 20000; ++i)
	{
		Sim.Step();
		if (Steps99 < 0 && i % 50 == 0)
		{
			bool bAll = true;
			// 98% of the reservoir depth: the dead-band leaves a linear head drift of up to ~0.05 cm/cell.
			for (int x = 0; x <= 19; ++x) { const FCell* C = Sim.FindCellPtr(x, 5, 0); if (!C || C->Volume < 0.98 * 600000.0) { bAll = false; break; } }
			if (bAll) Steps99 = i;
		}
		if (AllAsleep(Sim) && Steps99 >= 0) break;
	}
	double MinV = 1e30, MaxV = -1e30;
	for (int x = 0; x <= 19; ++x) { const FCell* C = Sim.FindCellPtr(x, 5, 0); MinV = std::min(MinV, C->Volume); MaxV = std::max(MaxV, C->Volume); }
	const double FarLevel = Sim.FindCellPtr(19, 5, 0)->Volume / 10000.0;
	std::printf("  all 20 cells >= 98%% of 60cm after %d steps (%.1f s sim); final level %.2f..%.2f cm, far end %.2f cm, asleep=%d\n",
		Steps99, Steps99 * 0.1, MinV / 10000.0, MaxV / 10000.0, FarLevel, AllAsleep(Sim) ? 1 : 0);
	std::printf("  boundaryIn=%.3f m3 (expected 12.0 within the dead-band gradient) error=%.3e\n", Sim.Ledger.BoundaryInflowCm3 / 1e6, Sim.Ledger.GetError());
	CHECK(Steps99 > 0 && Steps99 < 20000, "channel never reached 98%% fill");
	CHECK(MinV > 600000.0 - 20.0 * 0.05 * 10000.0 && MaxV <= 600000.0 + 1.0, "channel level not within dead-band of 60 cm");
	CHECK(AllAsleep(Sim), "channel did not settle");
	CHECK(RelMassError(Sim) < 1e-9, "mass error: %.3e", RelMassError(Sim));
}

// ---------------------------------------------------------------------------
// Test 4: vertical shaft into a cave (downward gravity flow + waterfall flags)
// ---------------------------------------------------------------------------
static void TestCaveShaft()
{
	std::printf("\n=== Test 4: cave shaft (downward flow, waterfall flag, level equalisation) ===\n");
	FTestWorld W;
	W.Solid = [](int x, int y, int z)
	{
		const bool bShaft = (x == 2 && y == 2 && z >= -3 && z <= 0);
		const bool bChamber = (y == 2 && z == -3 && x >= 1 && x <= 4);
		return !(bShaft || bChamber);
	};
	W.Fill = [](int, int, int) { return 0.0; };
	FHarnessHost H;
	FSimulation Sim;
	SetupSim(Sim, H, W, 0);
	const double Added = Sim.InjectWater(250.0, 250.0, 50.0, 50.0, 1000000.0);
	CHECK(std::fabs(Added - 1e6) < 1e-6, "injection failed");

	bool bSawWaterfall = false;
	int32_t bWaterfallSteps = 0;
	FCellKey WfKey{};
	int32_t FirstDropStep = -1;
	for (int i = 1; i <= 5000; ++i)
	{
		Sim.Step();
		for (const FCell& C : Sim.Cells)
		{
			if (C.bAlive && (C.Flags & CF_Waterfall))
			{
				bSawWaterfall = true;
				WfKey = C.Key;
				++bWaterfallSteps;
				if (FirstDropStep < 0) FirstDropStep = i;
			}
		}
		if (AllAsleep(Sim)) break;
	}
	std::printf("  waterfall flag first seen at step %d (waterfall-cell-steps=%d, e.g. cell (%d,%d,%d)); asleep=%d\n",
		FirstDropStep, bWaterfallSteps, WfKey.X, WfKey.Y, WfKey.Z, AllAsleep(Sim) ? 1 : 0);
	// 1 m^3 falls to the Z=-3 chamber (4 cells); the equilibrium depth 25 cm stays below the bottom of
	// the shaft cell at Z=-2, so the shaft above the chamber must end up dry.
	const FCellKey DryKeys[] = { {2, 2, 0}, {2, 2, -1}, {2, 2, -2} };
	for (const FCellKey& K : DryKeys)
	{
		const FCell* C = Sim.FindCellPtr(K.X, K.Y, K.Z);
		std::printf("    shaft cell (%d,%d,%d) = %.1f cm3 (expect 0)\n", K.X, K.Y, K.Z, C ? C->Volume : -1.0);
		CHECK(C && C->Volume < 500.0, "shaft cell above the chamber should be dry");
	}
	double MinV = 1e30, MaxV = -1e30;
	for (int x = 1; x <= 4; ++x)
	{
		const FCell* C = Sim.FindCellPtr(x, 2, -3);
		std::printf("    chamber cell (%d,2,-3) = %.1f cm3\n", x, C ? C->Volume : -1.0);
		if (C) { MinV = std::min(MinV, C->Volume); MaxV = std::max(MaxV, C->Volume); }
	}
	const double Expected = 1e6 / 4.0;
	std::printf("  expected 4 x %.1f cm3, got %.1f..%.1f (surface %.2f..%.2f cm), error=%.3e\n",
		Expected, MinV, MaxV, MinV / 10000.0, MaxV / 10000.0, Sim.Ledger.GetError());
	CHECK(bSawWaterfall, "no waterfall flag was ever raised during the fall");
	CHECK(std::fabs(MinV - Expected) < 2000.0 && std::fabs(MaxV - Expected) < 2000.0, "cave not levelled");
	CHECK(AllAsleep(Sim), "cave did not settle");
	CHECK(std::fabs(Sim.Ledger.CurrentVolumeCm3 - 1e6) < 1e-3, "lost water in cave");
	CHECK(RelMassError(Sim) < 1e-12, "mass error: %.3e", RelMassError(Sim));
}

// ---------------------------------------------------------------------------
// Test 5: basin levelling, jitter, sleep, determinism, gravity toggle, max speed
// ---------------------------------------------------------------------------
static void TestBasinAndDeterminism()
{
	std::printf("\n=== Test 5: 5x5 basin levelling, jitter, sleep, determinism ===\n");
	auto MakeWorld = [](FTestWorld& W)
	{
		W.Solid = [](int x, int y, int z)
		{
			// Closed basin: 5x5 floor at Z=0 (X,Y in 2..6), walls around it, open air only above the floor.
			if (x >= 2 && x <= 6 && y >= 2 && y <= 6 && z == 0) return false;
			return true;
		};
		W.Fill = [](int, int, int) { return 0.0; };
	};
	auto RunBasin = [&](FSimulation& Sim, FHarnessHost& H, double& OutTimeMs, int32_t& OutSteps, double& TotalInjected)
	{
		FTestWorld W;
		MakeWorld(W);
		SetupSim(Sim, H, W, 0);
		// 7 m^3 spread over the 25 floor cells, then an asymmetric corner injection (capacity-clipped).
		const double AddedA = Sim.InjectWater(450.0, 450.0, 50.0, 1000.0, 7000000.0);
		const double AddedB = Sim.InjectWater(250.0, 250.0, 50.0, 50.0, 900000.0); // corner cell (2,2,0)
		TotalInjected = AddedA + AddedB;
		const auto T0 = std::chrono::high_resolution_clock::now();
		OutSteps = 0;
		for (int i = 0; i < 20000; ++i)
		{
			Sim.Step();
			++OutSteps;
			if (AllAsleep(Sim)) break;
		}
		const auto T1 = std::chrono::high_resolution_clock::now();
		OutTimeMs = std::chrono::duration<double, std::milli>(T1 - T0).count();
	};

	FHarnessHost H1;
	FSimulation S1;
	double Ms1 = 0; int32_t Steps1 = 0; double Injected1 = 0;
	RunBasin(S1, H1, Ms1, Steps1, Injected1);
	const double Expected = Injected1 / 25.0;
	double MinV = 1e30, MaxV = -1e30, SumV = 0.0, MaxAdjDiffCm = 0.0;
	for (int x = 2; x <= 6; ++x)
		for (int y = 2; y <= 6; ++y)
		{
			const FCell* C = S1.FindCellPtr(x, y, 0);
			MinV = std::min(MinV, C->Volume); MaxV = std::max(MaxV, C->Volume); SumV += C->Volume;
			if (x < 6) MaxAdjDiffCm = std::max(MaxAdjDiffCm, std::fabs(C->Volume - S1.FindCellPtr(x + 1, y, 0)->Volume) / 10000.0);
			if (y < 6) MaxAdjDiffCm = std::max(MaxAdjDiffCm, std::fabs(C->Volume - S1.FindCellPtr(x, y + 1, 0)->Volume) / 10000.0);
		}
	std::printf("  injected=%.0f cm3; asleep after %d steps (%.1f s sim); final min=%.1f max=%.1f mean=%.1f (expected %.1f)\n",
		Injected1, Steps1, Steps1 * 0.1, MinV, MaxV, SumV / 25.0, Expected);
	std::printf("  surface spread(max-min)=%.4f cm, max adjacent head diff=%.4f cm (dead-band eps=0.05 cm)\n", (MaxV - MinV) / 10000.0, MaxAdjDiffCm);
	std::printf("  sim time %.3f ms for %d steps = %.1f us/step (25 water cells, harness build)\n", Ms1, Steps1, Ms1 * 1000.0 / Steps1);
	CHECK(std::fabs(SumV / 25.0 - Expected) < 1e-3, "mean volume mismatch");
	CHECK(MaxAdjDiffCm < 0.05 + 1e-3, "adjacent cells further apart than the dead-band");
	CHECK((MaxV - MinV) / 10000.0 < 0.5, "surface spread too large");
	CHECK(AllAsleep(S1), "basin did not sleep");

	// No-jitter: restart the same scenario and record the largest per-cell head change during the
	// last 8 awake steps (must be far below 0.1 cm) and check the state is frozen after sleep.
	{
		FHarnessHost HJ; FSimulation SJ; double MsJ = 0; int32_t StepsJ = 0; double InjJ = 0;
		RunBasin(SJ, HJ, MsJ, StepsJ, InjJ);
		// Re-run explicitly to sample the tail: simpler - rebuild and sample every step.
		FTestWorld WJ; MakeWorld(WJ); SetupSim(SJ, HJ, WJ, 0);
		SJ.InjectWater(450.0, 450.0, 50.0, 1000.0, 7000000.0);
		SJ.InjectWater(250.0, 250.0, 50.0, 50.0, 900000.0);
		double TailMaxHeadChangeCm = 0.0;
		std::vector<double> Prev = SnapshotVolumes(SJ);
		std::vector<double> Deltas;
		for (int32_t i = 0; i < 2000; ++i)
		{
			SJ.Step();
			std::vector<double> Cur = SnapshotVolumes(SJ);
			double MaxD = 0.0;
			for (size_t k = 0; k < Cur.size(); ++k) if (Cur[k] >= 0 && Prev[k] >= 0) MaxD = std::max(MaxD, std::fabs(Cur[k] - Prev[k]) / 10000.0);
			Deltas.push_back(MaxD);
			Prev.swap(Cur);
			if (AllAsleep(SJ)) break;
		}
		for (size_t k = (Deltas.size() > 8 ? Deltas.size() - 8 : 0); k < Deltas.size(); ++k) TailMaxHeadChangeCm = std::max(TailMaxHeadChangeCm, Deltas[k]);
		std::printf("  jitter: max per-cell head change in the last 8 awake steps = %.5f cm (< 0.1 cm)\n", TailMaxHeadChangeCm);
		CHECK(TailMaxHeadChangeCm < 0.1, "residual jitter above 0.1 cm");
	}
	CHECK(RelMassError(S1) < 1e-12, "mass error: %.3e", RelMassError(S1));
	// All velocities zero after sleep.
	double MaxSpeed = 0.0;
	for (const FCell& C : S1.Cells) if (C.bAlive) MaxSpeed = std::max(MaxSpeed, (double)std::sqrt(C.Vel[0] * C.Vel[0] + C.Vel[1] * C.Vel[1] + C.Vel[2] * C.Vel[2]));
	std::printf("  max speed after sleep = %.3f cm/s\n", MaxSpeed);
	CHECK(MaxSpeed < 1.0, "velocity did not decay in still water");
	// No jitter while awake near the end: check last 50 steps before sleep have no column above threshold.
	const std::vector<double> Snapshot = SnapshotVolumes(S1);
	for (int i = 0; i < 100; ++i) S1.Step();
	CHECK(SameVolumes(Snapshot, SnapshotVolumes(S1)), "asleep state changed");

	// Determinism: second identical run must produce bit-identical volumes and ledger.
	FHarnessHost H2;
	FSimulation S2;
	double Ms2 = 0; int32_t Steps2 = 0; double Injected2 = 0;
	RunBasin(S2, H2, Ms2, Steps2, Injected2);
	CHECK(Steps1 == Steps2, "determinism: different step counts %d vs %d", Steps1, Steps2);
	CHECK(SameVolumes(SnapshotVolumes(S1), SnapshotVolumes(S2)), "determinism: volumes differ");
	CHECK(S1.Ledger.CurrentVolumeCm3 == S2.Ledger.CurrentVolumeCm3 && S1.Ledger.GetError() == S2.Ledger.GetError(), "determinism: ledger differs");
	std::printf("  determinism: identical volumes/ledger across two runs (steps %d vs %d)\n", Steps1, Steps2);
}

// ---------------------------------------------------------------------------
// Test 6: gravity toggle and barrier displacement bookkeeping
// ---------------------------------------------------------------------------
static void TestGravityAndBarrierDisplacement()
{
	std::printf("\n=== Test 6: gravity toggle + barrier displacement ledger ===\n");
	FTestWorld W;
	W.Solid = [](int x, int y, int z)
	{
		// A 1x1x3 shaft: (2,2,z) z=-2..0
		return !(x == 2 && y == 2 && z >= -2 && z <= 0);
	};
	W.Fill = [](int, int, int) { return 0.0; };
	FHarnessHost H;
	FSimulation Sim;
	SetupSim(Sim, H, W, 0);
	Sim.InjectWater(250.0, 250.0, 50.0, 50.0, 1000000.0); // cell (2,2,0) full
	Sim.Tuning.bGravity = false;
	for (int i = 0; i < 200; ++i) Sim.Step();
	const FCell* Top = Sim.FindCellPtr(2, 2, 0);
	const FCell* Mid = Sim.FindCellPtr(2, 2, -1);
	std::printf("  gravity off: top=%.1f mid=%.1f bottom=%.1f\n", Top->Volume, Mid->Volume, Sim.FindCellPtr(2, 2, -2)->Volume);
	CHECK(std::fabs(Top->Volume - 1e6) < 1e-6 && Mid->Volume == 0.0, "gravity off should keep water in place");
	CHECK(RelMassError(Sim) < 1e-12, "mass error: %.3e", RelMassError(Sim));

	Sim.Tuning.bGravity = true;
	Sim.WakeAllColumns(); // the adapter calls this from SetGravityEnabled(true)
	int32_t Steps = 0;
	RunUntilSleep(Sim, 5000, &Steps);
	// A sealed vertical shaft settles with the bottom cell full and the cells above it dry (the water
	// surface is below the bottom of the cell at Z=-1).
	std::printf("  gravity on: top=%.1f mid=%.1f bottom=%.1f (expect 0 / ~0 / ~1e6); asleep after %d steps\n",
		Sim.FindCellPtr(2, 2, 0)->Volume, Sim.FindCellPtr(2, 2, -1)->Volume, Sim.FindCellPtr(2, 2, -2)->Volume, Steps);
	CHECK(std::fabs(Sim.FindCellPtr(2, 2, 0)->Volume) < 1e-6, "top cell should be dry after water fell");
	CHECK(Sim.FindCellPtr(2, 2, -1)->Volume < 1000.0, "mid cell should be nearly dry");
	CHECK(std::fabs(Sim.FindCellPtr(2, 2, -2)->Volume - 1e6) < 2000.0, "bottom cell not filled by gravity");
	CHECK(RelMassError(Sim) < 1e-12, "mass error after falling: %.3e", RelMassError(Sim));

	// Barrier placed on the full bottom cell displaces its water and books it as debug removed.
	const double Before = Sim.Ledger.CurrentVolumeCm3;
	std::vector<FCellKey> Changed;
	const int32_t Added = Sim.AddBarriers(250.0, 250.0, -150.0, 10.0, 0, Changed); // cell (2,2,-2)
	const double Displaced = Before - Sim.Ledger.CurrentVolumeCm3;
	std::printf("  barrier at (2,2,-2): added=%d displaced=%.1f cm3 debugRemoved=%.1f error=%.3e\n", Added, Displaced, Sim.Ledger.DebugRemovedCm3, Sim.Ledger.GetError());
	CHECK(Added == 1 && Displaced > 990000.0, "barrier did not displace water");
	CHECK(std::fabs(Sim.Ledger.DebugRemovedCm3 - Displaced) < 1e-6, "displacement not booked as debug removed");
	CHECK(Sim.FindCellPtr(2, 2, -2)->Volume == 0.0, "barrier cell holds water");
	CHECK(RelMassError(Sim) < 1e-12, "mass error after barrier: %.3e", RelMassError(Sim));

	// Inject 0.5 m3 into the top cell while the bottom is blocked, then remove the barrier: the water
	// must fall into the bottom cell (equilibrium: bottom 0.5, mid/top dry).
	const double Added2 = Sim.InjectWater(250.0, 250.0, 50.0, 50.0, 500000.0);
	CHECK(std::fabs(Added2 - 500000.0) < 1e-6, "injection while dammed failed");
	for (int i = 0; i < 50; ++i) Sim.Step();
	// The dammed water falls from the top cell into the cell above the barrier (mid), which holds it.
	const double TopMid = Sim.FindCellPtr(2, 2, 0)->Volume + Sim.FindCellPtr(2, 2, -1)->Volume;
	std::printf("  dammed: top=%.1f mid=%.1f bottom=%.1f (barrier); top+mid=%.1f (expect 500205)\n",
		Sim.FindCellPtr(2, 2, 0)->Volume, Sim.FindCellPtr(2, 2, -1)->Volume, Sim.FindCellPtr(2, 2, -2)->Volume, TopMid);
	CHECK(Sim.FindCellPtr(2, 2, -2)->Volume == 0.0, "water leaked through barrier");
	CHECK(std::fabs(TopMid - 500205.0) < 1.0, "dammed water not held above the barrier");
	CHECK(Sim.FindCellPtr(2, 2, 0)->Volume < 1000.0, "top cell should drain into mid");
	const int32_t Removed = Sim.RemoveBarriers(250.0, 250.0, -150.0, 10.0, Changed);
	CHECK(Removed == 1, "barrier not removed");
	RunUntilSleep(Sim, 5000, &Steps);
	std::printf("  after undam + fall: top=%.1f mid=%.1f bottom=%.1f (expect bottom ~500000); debugIn=%.0f debugOut=%.1f error=%.3e\n",
		Sim.FindCellPtr(2, 2, 0)->Volume, Sim.FindCellPtr(2, 2, -1)->Volume, Sim.FindCellPtr(2, 2, -2)->Volume,
		Sim.Ledger.DebugInjectedCm3, Sim.Ledger.DebugRemovedCm3, Sim.Ledger.GetError());
	CHECK(std::fabs(Sim.FindCellPtr(2, 2, -2)->Volume - 500205.0) < 1000.0, "bottom not refilled after undam");
	CHECK(Sim.FindCellPtr(2, 2, 0)->Volume < 200.0 && Sim.FindCellPtr(2, 2, -1)->Volume < 1000.0, "upper cells not drained after undam");
	CHECK(std::fabs(Sim.Ledger.DebugInjectedCm3 - 1500000.0) < 1e-6, "debug injected mismatch");
	CHECK(RelMassError(Sim) < 1e-12, "mass error after undam: %.3e", RelMassError(Sim));

	// DrainWater on the partially-full bottom cell returns its volume and keeps the ledger exact.
	const int32_t Removed2 = Sim.AddBarriers(-10000.0, -10000.0, -10000.0, 1.0, 0, Changed); // outside: no-op
	const double Drained = Sim.DrainWater(250.0, 250.0, -150.0, 50.0);
	std::printf("  drain bottom cell: removed=%.1f (outside op changed=%d) error=%.3e\n", Drained, Removed2, Sim.Ledger.GetError());
	CHECK(std::fabs(Drained - 500205.0) < 1000.0, "drain did not remove ~500205");
	CHECK(Sim.FindCellPtr(2, 2, -2)->Volume == 0.0, "drained cell still has water");
	CHECK(RelMassError(Sim) < 1e-12, "mass error after drain: %.3e", RelMassError(Sim));
}

// ---------------------------------------------------------------------------
// Performance: 3x3 chunk columns (R=1), flat 96x96 basin filled to 30 cm.
// ---------------------------------------------------------------------------
static void TestPerformance()
{
	std::printf("\n=== Performance: 9 chunk columns (R=1), 9216 water cells at rest/settling ===\n");
	FTestWorld W;
	W.Solid = [](int x, int y, int z) { return z < 0; }; // flat ground, air for z >= 0
	W.Fill = [](int, int, int) { return 0.0; };
	FHarnessHost H;
	FSimulation Sim;
	const auto TA = std::chrono::high_resolution_clock::now();
	SetupSim(Sim, H, W, 1, 1, 1);
	const auto TB = std::chrono::high_resolution_clock::now();
	const double ActivationMs = std::chrono::duration<double, std::milli>(TB - TA).count();
	int32_t ActiveCells = 0, WaterCells = 0, Waterfalls = 0, SleepingCols = 0, ActiveCols = 0;
	Sim.ComputeCounts(ActiveCells, WaterCells, Waterfalls, SleepingCols, ActiveCols);
	std::printf("  activation: %d columns, %d cells, %d water cells, terrain queries=%lld, time=%.2f ms (synthetic host, no hydrology)\n",
		ActiveCols, ActiveCells, WaterCells, H.TerrainQueries, ActivationMs);

	// Fill every air cell at Z=0 with 30 cm of water (0.3 m3 each), huge over-injection is clipped by capacity.
	const double Added = Sim.InjectWater(4830.0, 4830.0, 50.0, 9000.0, 9216.0 * 0.3e6);
	Sim.ComputeCounts(ActiveCells, WaterCells, Waterfalls, SleepingCols, ActiveCols);
	std::printf("  injected %.3f m3 -> %d water cells\n", Added / 1e6, WaterCells);

	const int32_t MeasureSteps = 400;
	const auto T0 = std::chrono::high_resolution_clock::now();
	int32_t AwakeSteps = 0;
	for (int32_t i = 0; i < MeasureSteps; ++i) { Sim.Step(); if (!AllAsleep(Sim)) ++AwakeSteps; }
	const auto T1 = std::chrono::high_resolution_clock::now();
	const double Ms = std::chrono::duration<double, std::milli>(T1 - T0).count();
	std::printf("  400 steps (awake in %d): %.2f ms total, %.3f ms/step = %.1f us/step, F(fluent)=%zu\n",
		AwakeSteps, Ms, Ms / MeasureSteps, Ms * 1000.0 / MeasureSteps, Sim.Fluent.size());

	// Time to full sleep.
	const auto T2 = std::chrono::high_resolution_clock::now();
	int32_t ExtraSteps = 0;
	for (; ExtraSteps < 20000; ++ExtraSteps) { Sim.Step(); if (AllAsleep(Sim)) break; }
	const auto T3 = std::chrono::high_resolution_clock::now();
	const double SleepMs = std::chrono::duration<double, std::milli>(T3 - T2).count();
	std::printf("  settles after +%d steps (total %.1f s sim), %.3f ms/step average; asleep=%d error=%.3e\n",
		ExtraSteps, (MeasureSteps + ExtraSteps) * 0.1, SleepMs / std::max(1, ExtraSteps), AllAsleep(Sim) ? 1 : 0, Sim.Ledger.GetError());

	// Cost of a step while everything is asleep.
	const auto T4 = std::chrono::high_resolution_clock::now();
	for (int32_t i = 0; i < MeasureSteps; ++i) Sim.Step();
	const auto T5 = std::chrono::high_resolution_clock::now();
	const double SleepStepMs = std::chrono::duration<double, std::milli>(T5 - T4).count() / MeasureSteps;
	std::printf("  sleeping step cost: %.4f ms/step (F=%zu)\n", SleepStepMs, Sim.Fluent.size());

	// Peak single-step time while settling fresh (re-inject a perturbation into one cell to wake).
	Sim.InjectWater(100.0, 100.0, 50.0, 50.0, 900000.0);
	double PeakMs = 0.0, SumMs = 0.0;
	for (int32_t i = 0; i < 100; ++i)
	{
		const auto A = std::chrono::high_resolution_clock::now();
		Sim.Step();
		const auto B = std::chrono::high_resolution_clock::now();
		const double D = std::chrono::duration<double, std::milli>(B - A).count();
		PeakMs = std::max(PeakMs, D); SumMs += D;
	}
	std::printf("  after corner perturbation (awake): avg %.3f ms/step, peak %.3f ms/step\n", SumMs / 100.0, PeakMs);
}

// ---------------------------------------------------------------------------
// Helpers for deep-lake tests (reproduce the A9 bug: natural terrain height H far below
// the baseline hydrology lake surface, deep basin bed).
// ---------------------------------------------------------------------------
struct FLakeSpec
{
	double SurfaceZ = 1643.0;
	double BedZ = 500.0;
	double NaturalTerrainH = 600.0; // pre-carve terrain height at the column centre
};

static void FillLakeWorld(FTestWorld& W, const FLakeSpec& Lake, int32_t BedSolidZ, int32_t Radius = 0)
{
	W.Height = [Lake](double, double) { return Lake.NaturalTerrainH; };
	W.Solid = [BedSolidZ](int, int, int z) { return z < BedSolidZ; };
	W.Fill = [Lake](int, int, int z)
	{
		return std::clamp((Lake.SurfaceZ - static_cast<double>(z) * 100.0) / 100.0, 0.0, 1.0);
	};
	W.HasWaterAt = [](int, int) { return true; };
	W.WaterSurfaceZ = [Lake](int, int) { return Lake.SurfaceZ; };
	W.WaterBedZ = [Lake](int, int) { return Lake.BedZ; };
}

// ---------------------------------------------------------------------------
// Test 7: Deep lake with low natural terrain (the A9 bug): the active column must cover the
// baseline surface (1643) and the full depth to the bed (500); QueryWaterAt-equivalent column
// queries report the true depth while "diving"; deep full water is dormant (cheap); no fake
// waterfalls; digging/draining deep water wakes dormant neighbours and settles back.
// ---------------------------------------------------------------------------
static void TestDeepLakeLowTerrain()
{
	std::printf("\n=== Test 7: deep lake, natural H=600 << lake surface 1643, bed 500 (A9 deep-lake bug) ===\n");
	FLakeSpec Lake;
	Lake.SurfaceZ = 1643.0;
	Lake.BedZ = 500.0;
	Lake.NaturalTerrainH = 600.0; // natural terrain far below the lake surface
	FTestWorld W;
	FillLakeWorld(W, Lake, /*BedSolidZ=*/5);
	FHarnessHost H;
	FSimulation Sim;
	SetupSim(Sim, H, W, 0);

	const FColumn& Col = Sim.Columns[Sim.ColumnMap.begin()->second];
	const int32_t ZMin = Col.ZMin, ZMax = Col.ZMax, Layers = Col.Layers;
	std::printf("  active column layers=%d Z=[%d..%d] (old terrain-only range would be [%d..%d])\n", Layers, ZMin, ZMax, -2, 8);
	CHECK(ZMin <= -3, "range bottom does not include the bed margin (ZMin=%d)", ZMin);
	CHECK(ZMax >= 17, "range top does not include the water surface + margin (ZMax=%d)", ZMax);
	CHECK(Layers == 22, "unexpected layer count %d (expected 22)", Layers);

	// Query-equivalent column water at the lake centre: surface 1643, bed 500, depth 1143.
	const FColumnWater CW = Sim.GetColumnWater(10, 10);
	CHECK(CW.bActiveColumn && CW.bHasWater, "column has no water");
	std::printf("  column water: surface=%.1f bed=%.1f depth=%.1f cm\n", CW.SurfaceZ, CW.BedZ, CW.SurfaceZ - CW.BedZ);
	CHECK(std::fabs(CW.SurfaceZ - 1643.0) < 1e-6, "surface %.3f != 1643", CW.SurfaceZ);
	CHECK(std::fabs(CW.BedZ - 500.0) < 1e-6, "bed %.3f != 500", CW.BedZ);
	CHECK(std::fabs((CW.SurfaceZ - CW.BedZ) - 1143.0) < 1e-6, "column depth %.3f != 1143", CW.SurfaceZ - CW.BedZ);
	// "Diving": the water column covers the camera from the surface down to the bed.
	const double DiveZ[] = { 1643.0, 1500.0, 1200.0, 800.0, 520.0 };
	for (double Z : DiveZ)
	{
		const bool bIn = (Z <= CW.SurfaceZ + 1e-3) && (Z >= CW.BedZ - 1e-3);
		const double Submersion = CW.SurfaceZ - Z;
		std::printf("    dive Z=%.0f -> inWater=%d submersion=%.0f cm (expected %.0f)\n", Z, bIn ? 1 : 0, Submersion, 1643.0 - Z);
		CHECK(bIn, "not underwater at Z=%.0f", Z);
		CHECK(std::fabs(Submersion - (1643.0 - Z)) < 1e-6, "wrong submersion at Z=%.0f", Z);
	}
	CHECK(!((480.0 <= CW.SurfaceZ) && (480.0 >= CW.BedZ)), "point below the bed must not be underwater");

	// Dormant deep water: only the partial surface cells + the air frontier above them are fluent.
	int32_t Active = 0, Water = 0, Falls = 0, Sleeping = 0, ActiveCols = 0;
	Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
	std::printf("  cells=%d waterCells=%d fluent=%zu (partial surface 1024 + air frontier 1024; deep full cells dormant)\n", Active, Water, Sim.Fluent.size());
	CHECK(Water == 12 * 1024, "water cell count %d != 12288", Water);
	// Stage 5.9: the dry air cell directly above a partial water cell is no longer frontier (it can never receive water): fluent = 1024 partial surface cells only.
	CHECK(Sim.Fluent.size() + Sim.PendingFluent.size() == 1024, "fluent size %zu != 1024 (dormant optimisation, Stage 5.9 air-above exclusion)", Sim.Fluent.size() + Sim.PendingFluent.size());

	// Still water: no flux, no waterfall flags, sleeps within a few steps, ledger stays exact.
	const auto T0 = std::chrono::high_resolution_clock::now();
	int32_t Steps = 0;
	const std::vector<double> Before = SnapshotVolumes(Sim);
	RunUntilSleep(Sim, 50, &Steps);
	const auto T1 = std::chrono::high_resolution_clock::now();
	Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
	std::printf("  still lake: %d steps to sleep (%.3f ms total, %.1f us/step), waterfalls=%d, error=%.3e, idle=%d\n",
		Steps, std::chrono::duration<double, std::milli>(T1 - T0).count(), std::chrono::duration<double, std::micro>(T1 - T0).count() / std::max(1, Steps), Falls, Sim.Ledger.GetError(), Sim.IsIdle() ? 1 : 0);
	CHECK(Steps >= 6 && Steps <= 12, "still lake took %d steps to sleep", Steps);
	CHECK(Falls == 0, "spurious waterfall flags in the lake: %d", Falls);
	CHECK(SameVolumes(Before, SnapshotVolumes(Sim)), "still lake changed volumes");
	CHECK(Sim.Ledger.GetError() == 0.0, "ledger error %.3e", Sim.Ledger.GetError());
	CHECK(Sim.IsIdle(), "simulation not idle");

	// Drain one deep full cell (10,10,10): its dormant full neighbours must feed it; equilibrium
	// spreads the missing 1 m^3 over the whole 32x32 surface (+557 cm^3 per cell -> 43.06 cm).
	const double Drained = Sim.DrainWater(1050.0, 1050.0, 1050.0, 50.0);
	CHECK(std::fabs(Drained - 1e6) < 1e-6, "drained %.1f != 1e6", Drained);
	int32_t RefillSteps = 0;
	RunUntilSleep(Sim, 20000, &RefillSteps);
	const FCell* Hole = Sim.FindCellPtr(10, 10, 10);
	double MinSurf = 1e30, MaxSurf = -1e30, MeanSurf = 0.0;
	for (int y = 0; y < 32; ++y)
	{
		for (int x = 0; x < 32; ++x)
		{
			const FCell* C = Sim.FindCellPtr(x, y, 16);
			MinSurf = std::min(MinSurf, C->Volume); MaxSurf = std::max(MaxSurf, C->Volume); MeanSurf += C->Volume;
		}
	}
	MeanSurf /= 1024.0;
	bool bDeepAllFull = true;
	for (int z = 5; z <= 15; ++z)
		for (int y = 0; y < 32; y += 7)
			for (int x = 0; x < 32; x += 7)
			{
				const FCell* C = Sim.FindCellPtr(x, y, z);
				if (C->Volume < 1e6 - 500.0) bDeepAllFull = false;
			}
	// The drained 1 m^3 is booked as DebugRemoved, so the remaining water spreads over the surface:
	// mean = 430,000 - 1,000,000 / 1024 = 429,023.4 cm^3.
	const double ExpectedSurf = 0.43e6 - 1e6 / 1024.0;
	std::printf("  drain deep cell -> refill in %d steps: hole=%.1f, surface cells mean=%.1f (expected %.1f), min=%.1f max=%.1f, deep full=%d, error=%.3e\n",
		RefillSteps, Hole->Volume, MeanSurf, ExpectedSurf, MinSurf, MaxSurf, bDeepAllFull ? 1 : 0, Sim.Ledger.GetError());
	CHECK(Hole->Volume > 1e6 - 1000.0, "deep cell was not refilled to full (%.1f)", Hole->Volume);
	CHECK(bDeepAllFull, "some deep cells stayed below full");
	CHECK(std::fabs(MeanSurf - ExpectedSurf) < 1000.0, "surface mean %.1f off %.1f", MeanSurf, ExpectedSurf);
	CHECK((MaxSurf - MinSurf) / 10000.0 < 32.0 * 0.05 + 0.05, "surface spread too large (%.2f cm)", (MaxSurf - MinSurf) / 10000.0);
	CHECK(std::fabs(Sim.Ledger.DebugRemovedCm3 - 1e6) < 1e-6, "debug removed mismatch");
	CHECK(std::fabs(Sim.Ledger.GetError()) < 1e-3, "ledger error after refill %.3e", Sim.Ledger.GetError());
	Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
	CHECK(Falls == 0, "spurious waterfall flags after refill: %d", Falls);
	std::printf("  after refill: waterCells=%d fluent=%zu waterfalls=%d\n", Water, Sim.Fluent.size(), Falls);
}

// ---------------------------------------------------------------------------
// Test 8: Deep lake at the active-region border: no artificial boundary exchange, and real
// spills at the border (dormant full cells at the XY edge) work.
// ---------------------------------------------------------------------------
static void TestDeepLakeBoundary()
{
	std::printf("\n=== Test 8: deep lake boundary (same level / higher outside / lower outside) ===\n");
	FLakeSpec Lake;
	Lake.SurfaceZ = 1643.0;
	Lake.BedZ = 500.0;
	Lake.NaturalTerrainH = 600.0;

	// 8a: identical baseline outside the active column -> zero boundary flow, nothing moves.
	{
		FTestWorld W;
		FillLakeWorld(W, Lake, 5);
		FHarnessHost H;
		FSimulation Sim;
		SetupSim(Sim, H, W, 0);
		const std::vector<double> Before = SnapshotVolumes(Sim);
		int32_t Steps = 0;
		RunUntilSleep(Sim, 50, &Steps);
		int32_t Active = 0, Water = 0, Falls = 0, Sleeping = 0, ActiveCols = 0;
		Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
		std::printf("  8a same-level border: steps=%d boundaryIn=%.6f boundaryOut=%.6f falls=%d sameVolumes=%d\n", Steps, Sim.Ledger.BoundaryInflowCm3, Sim.Ledger.BoundaryOutflowCm3, Falls, SameVolumes(Before, SnapshotVolumes(Sim)) ? 1 : 0);
		CHECK(Sim.Ledger.BoundaryInflowCm3 == 0.0 && Sim.Ledger.BoundaryOutflowCm3 == 0.0, "unexpected boundary exchange at equal level");
		CHECK(Falls == 0, "spurious waterfall flags at the lake border");
		CHECK(SameVolumes(Before, SnapshotVolumes(Sim)), "lake changed without a head difference");
	}

	// 8b: outside surface 10 cm higher -> the active lake fills to 1653 (1024 surface cells +100k each).
	{
		FLakeSpec Outside = Lake; Outside.SurfaceZ = 1653.0;
		FTestWorld W;
		FillLakeWorld(W, Lake, 5);
		W.Fill = [Lake, Outside](int x, int y, int z)
		{
			const bool bInside = (x >= 0 && x < 32 && y >= 0 && y < 32);
			const double S = bInside ? Lake.SurfaceZ : Outside.SurfaceZ;
			return std::clamp((S - static_cast<double>(z) * 100.0) / 100.0, 0.0, 1.0);
		};
		FHarnessHost H;
		FSimulation Sim;
		SetupSim(Sim, H, W, 0);
		int32_t Steps = 0;
		RunUntilSleep(Sim, 20000, &Steps);
		const FCell* Surf = Sim.FindCellPtr(0, 10, 16);
		const FCell* Deep = Sim.FindCellPtr(0, 10, 8);
		int32_t Active = 0, Water = 0, Falls = 0, Sleeping = 0, ActiveCols = 0;
		Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
		std::printf("  8b outside +10 cm: steps=%d borderZ16=%.0f (expect ~530000) borderZ8=%.0f boundaryIn=%.3f m3 (expect 102.4) error=%.3e falls=%d\n",
			Steps, Surf->Volume, Deep->Volume, Sim.Ledger.BoundaryInflowCm3 / 1e6, Sim.Ledger.GetError(), Falls);
		CHECK(std::fabs(Surf->Volume - 530000.0) < 1500.0, "border surface cell %.0f != ~530000", Surf->Volume);
		CHECK(Deep->Volume > 999500.0, "deep border cell lost water");
		// Dead-band: a 16-cell path can settle up to 16 * 0.05 cm below 530,000 -> inflow a few % short.
		CHECK(std::fabs(Sim.Ledger.BoundaryInflowCm3 - 102.4e6) < 6.0e6, "boundary inflow %.0f != ~102.4e6", Sim.Ledger.BoundaryInflowCm3);
		CHECK(Sim.Ledger.BoundaryOutflowCm3 == 0.0, "unexpected boundary outflow");
		CHECK(std::fabs(Sim.Ledger.GetError()) < 1e-3, "ledger error %.3e", Sim.Ledger.GetError());
		CHECK(Falls == 0, "spurious waterfall flags while raising the lake");
	}

	// 8c: outside surface 83 cm lower (1560) -> full border cells at Z=15 drain to 60 cm, the
	// Z=16 surface layer empties, total boundary outflow = 1024 * (430k + 400k) = 849.9 m^3.
	{
		FLakeSpec Outside = Lake; Outside.SurfaceZ = 1560.0;
		FTestWorld W;
		FillLakeWorld(W, Lake, 5);
		W.Fill = [Lake, Outside](int x, int y, int z)
		{
			const bool bInside = (x >= 0 && x < 32 && y >= 0 && y < 32);
			const double S = bInside ? Lake.SurfaceZ : Outside.SurfaceZ;
			return std::clamp((S - static_cast<double>(z) * 100.0) / 100.0, 0.0, 1.0);
		};
		FHarnessHost H;
		FSimulation Sim;
		SetupSim(Sim, H, W, 0);
		int32_t Steps = 0;
		RunUntilSleep(Sim, 50000, &Steps);
		const FCell* Surf16 = Sim.FindCellPtr(16, 10, 16);
		const FCell* Mid16 = Sim.FindCellPtr(16, 10, 15);
		const FCell* Border15 = Sim.FindCellPtr(0, 10, 15);
		int32_t Active = 0, Water = 0, Falls = 0, Sleeping = 0, ActiveCols = 0;
		Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
		double Min15 = 1e30, Max15 = -1e30, Mean15 = 0.0, Max16 = 0.0;
		for (int y = 0; y < 32; ++y)
		{
			for (int x = 0; x < 32; ++x)
			{
				const double V = Sim.FindCellPtr(x, y, 15)->Volume;
				Min15 = std::min(Min15, V); Max15 = std::max(Max15, V); Mean15 += V;
				Max16 = std::max(Max16, Sim.FindCellPtr(x, y, 16)->Volume);
			}
		}
		Mean15 /= 1024.0;
		const double ExpectedOut = 1024.0 * (430000.0 + 400000.0);
		std::printf("  8c outside -83 cm: steps=%d z16(max)=%.0f z15: inner=%.0f border=%.0f min=%.0f max=%.0f mean=%.0f (expect ~600000); boundaryOut=%.3f m3 (expect %.3f) error=%.3e falls=%d\n",
			Steps, Max16, Mid16->Volume, Border15->Volume, Min15, Max15, Mean15, Sim.Ledger.BoundaryOutflowCm3 / 1e6, ExpectedOut / 1e6, Sim.Ledger.GetError(), Falls);
		CHECK(Max16 < 500.0, "top layer did not empty");
		CHECK(std::fabs(Mean15 - 600000.0) < 3000.0, "Z=15 layer mean %.0f not at ~600000", Mean15);
		CHECK(Max15 - Min15 < 32.0 * 0.05 * 10000.0 + 1000.0, "Z=15 layer spread too large (%.0f)", Max15 - Min15);
		CHECK(std::fabs(Sim.Ledger.BoundaryOutflowCm3 - ExpectedOut) < 6.0e6, "boundary outflow %.0f != ~%.0f", Sim.Ledger.BoundaryOutflowCm3, ExpectedOut);
		CHECK(Sim.Ledger.BoundaryInflowCm3 == 0.0, "unexpected boundary inflow");
		CHECK(std::fabs(Sim.Ledger.GetError()) < 1e-3, "ledger error %.3e", Sim.Ledger.GetError());
		CHECK(Falls == 0, "spurious waterfall flags during slow border spill (dh 40 cm < 80 cm)");
	}
}

// ---------------------------------------------------------------------------
// Test 9: ComputeColumnRange unit checks.
// ---------------------------------------------------------------------------
static void TestColumnRangeMath()
{
	std::printf("\n=== Test 9: ComputeColumnRange (range semantics) ===\n");
	auto Show = [](const char* Label, const FColumnRange& R)
	{
		std::printf("  %-46s -> [%.0f .. %.0f] cm (%d layers)\n", Label, R.BottomZcm, R.TopZcm, static_cast<int>(std::floor(R.TopZcm / 100.0) - std::floor(R.BottomZcm / 100.0) + 1));
	};
	FColumnRange R = ComputeColumnRange(600.0, 200, 800, false, -1e30, 1e30);
	Show("land H=600", R);
	CHECK(R.BottomZcm == -200.0 && R.TopZcm == 800.0, "land range changed");
	R = ComputeColumnRange(600.0, 200, 800, true, 1643.0, 500.0);
	Show("lake H=600 surface=1643 bed=500 (A9 basin)", R);
	CHECK(R.BottomZcm == -300.0 && R.TopZcm == 1843.0, "A9 basin range wrong");
	R = ComputeColumnRange(1700.0, 200, 800, true, 1643.0, 500.0);
	Show("lake H=1700 surface=1643 bed=500", R);
	CHECK(R.BottomZcm == -300.0 && R.TopZcm == 1900.0, "lake with high rim wrong");
	R = ComputeColumnRange(9000.0, 200, 800, true, 1643.0, 500.0);
	Show("lake H=9000 (extreme cliff column)", R);
	CHECK(R.BottomZcm <= -300.0 + 1e-9 && R.TopZcm >= 1842.0 && (R.TopZcm - R.BottomZcm) <= 6300.0 + 1e-9, "extreme H range must still cover the water and stay within 64 layers");
	R = ComputeColumnRange(1650.0, 200, 800, true, 1800.0, -2200.0);
	Show("30 m lake surface=1800 bed=-2200", R);
	CHECK(R.BottomZcm == -3000.0 && R.TopZcm == 2000.0, "30 m lake range wrong");
	R = ComputeColumnRange(1650.0, 200, 800, true, 1800.0, -8000.0);
	Show("80 m lake capped at 42 m below the surface", R);
	CHECK(R.BottomZcm == 1800.0 - 4200.0 - 800.0 && R.TopZcm == 2000.0, "80 m lake cap wrong");
	CHECK((R.TopZcm - R.BottomZcm) <= 6400.0, "capped range exceeds 64 layers");
}

// ---------------------------------------------------------------------------
// Test 10: performance of a large deep lake (9 columns, 40 m deep, 368k water cells,
// only the partial surface + air frontier fluent).
// ---------------------------------------------------------------------------
static void TestDeepLakePerformance()
{
	std::printf("\n=== Test 10: 3x3 chunk columns (R=1), 40 m deep flat lake (368,640 water cells) ===\n");
	FLakeSpec Lake;
	Lake.SurfaceZ = 2950.0;
	Lake.BedZ = -1000.0;
	Lake.NaturalTerrainH = 1000.0;
	FTestWorld W;
	FillLakeWorld(W, Lake, /*BedSolidZ=*/-10);
	FHarnessHost H;
	FSimulation Sim;
	const auto TA = std::chrono::high_resolution_clock::now();
	Sim.Host = &H;
	Sim.SetVerticalRange(200, 800);
	H.World = &W;
	Sim.UpdateActiveRegions(0, 0, 1);
	Sim.FlushAllPendingActivations();
	const auto TB = std::chrono::high_resolution_clock::now();
	int32_t Active = 0, Water = 0, Falls = 0, Sleeping = 0, ActiveCols = 0;
	Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
	const size_t FluentActivated = Sim.Fluent.size() + Sim.PendingFluent.size();
	std::printf("  activation: %d columns, %d cells, %d water cells, %zu fluent, terrain queries=%lld, range scans=%lld, time=%.2f ms (synthetic host)\n",
		ActiveCols, Active, Water, FluentActivated, H.TerrainQueries, H.RangeScans, std::chrono::duration<double, std::milli>(TB - TA).count());
	CHECK(ActiveCols == 9, "expected 9 columns");
	CHECK(Water == 9 * 1024 * 40, "water cells %d != 368640", Water);
	// Stage 5.9: surface 9216 only (dry air above the surface excluded from the frontier).
	CHECK(FluentActivated == 9216, "fluent %zu != 9216 (surface only; Stage 5.9 air-above exclusion)", FluentActivated);

	const int32_t MeasureSteps = 400;
	const auto T0 = std::chrono::high_resolution_clock::now();
	for (int32_t i = 0; i < MeasureSteps; ++i)
	{
		Sim.Step();
		if (Sim.IsIdle()) { /* still counts as a zero-work step in the UE Tick */ }
	}
	const auto T1 = std::chrono::high_resolution_clock::now();
	const double Ms = std::chrono::duration<double, std::milli>(T1 - T0).count();
	std::printf("  400 raw Step() calls: %.2f ms total = %.3f ms/step (%.1f us/step), asleep=%d, error=%.3e\n",
		Ms, Ms / MeasureSteps, Ms * 1000.0 / MeasureSteps, AllAsleep(Sim) ? 1 : 0, Sim.Ledger.GetError());
	CHECK(AllAsleep(Sim), "deep lake did not sleep");
	CHECK(std::fabs(Sim.Ledger.GetError()) < 1e-3, "ledger error %.3e", Sim.Ledger.GetError());

	// Awake cost: disturb the surface slightly (inject 0.5 m^3 at the corner) and measure.
	Sim.InjectWater(50.0, 50.0, 50.0 + Lake.SurfaceZ, 50.0, 500000.0);
	double PeakMs = 0.0, SumMs = 0.0;
	for (int32_t i = 0; i < 100; ++i)
	{
		const auto A = std::chrono::high_resolution_clock::now();
		Sim.Step();
		const auto B = std::chrono::high_resolution_clock::now();
		const double D = std::chrono::duration<double, std::milli>(B - A).count();
		PeakMs = std::max(PeakMs, D); SumMs += D;
	}
	std::printf("  after 0.5 m3 corner perturbation (awake): avg %.3f ms/step, peak %.3f ms/step\n", SumMs / 100.0, PeakMs);
}

// ---------------------------------------------------------------------------
// Test 11: column activated while its chunks are not loaded yet (provisional solid):
//  - saved delta overrides must survive activation (not be erased) and be restored on chunk load;
//  - OnChunkReady must materialise the baseline hydrology water of the deep lake (surface + full depth);
//  - after loading, the lake is at rest, no waterfall flags, ledger exact.
// ---------------------------------------------------------------------------
static void TestProvisionalActivationAndSavedOverride()
{
	std::printf("\n=== Test 11: deep lake activated before chunks load -> OnChunkReady restores water + saved override ===\n");
	FLakeSpec Lake;
	Lake.SurfaceZ = 1643.0;
	Lake.BedZ = 500.0;
	Lake.NaturalTerrainH = 600.0;
	FTestWorld W;
	FillLakeWorld(W, Lake, /*BedSolidZ=*/5);
	bool bChunkLoaded = false;
	W.Loaded = [&bChunkLoaded](int, int, int z) { return z < 0 ? true : bChunkLoaded; }; // chunk Z>=0 (the lake water) not loaded at activation
	FHarnessHost H;
	FSimulation Sim;
	// Saved override for one deep cell, stored before the column exists (persistence restore path).
	const FCellKey OverrideKey{ 10, 10, 10 };
	const double OverrideVol = 400000.0;
	H.World = &W;
	Sim.Reset();
	Sim.Host = &H;
	Sim.SetVerticalRange(200, 800);
	Sim.ApplyDeltaCell(OverrideKey, OverrideVol, false);
	CHECK(Sim.DeltaVolumes.size() == 1 && Sim.DeltaVolumes[OverrideKey] == OverrideVol, "saved override not stored");
	Sim.UpdateActiveRegions(0, 0, 0);
	Sim.FlushAllPendingActivations();
	const FColumn* Col = Sim.FindColumn(0, 0);
	CHECK(Col != nullptr && Col->ZMin == -3 && Col->ZMax == 18, "column range wrong (ZMin=%d ZMax=%d)", Col ? Col->ZMin : 999, Col ? Col->ZMax : 999);
	int32_t Active = 0, Water = 0, Falls = 0, Sleeping = 0, ActiveCols = 0;
	Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
	std::printf("  before chunk load: columns=%d cells=%d waterCells=%d ledgerCurrent=%.0f deltaRecords=%zu (override must survive)\n",
		ActiveCols, Active, Water, Sim.Ledger.CurrentVolumeCm3, Sim.DeltaVolumes.size());
	CHECK(Water == 0, "provisional-solid column should hold no water yet");
	CHECK(Sim.DeltaVolumes.count(OverrideKey) == 1 && Sim.DeltaVolumes[OverrideKey] == OverrideVol, "provisional activation erased the saved override");

	// Chunk (0,0,0) becomes ready: layers Z=0..18 are re-evaluated; Z<0 was already solid/loaded.
	bChunkLoaded = true;
	Sim.OnChunkReady(0, 0, 0);
	Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
	const FColumnWater CW = Sim.GetColumnWater(10, 10);
	const FCell* Ov = Sim.FindCellPtr(10, 10, 10);
	const FCell* FullCell = Sim.FindCellPtr(20, 20, 7);
	const FCell* SurfCell = Sim.FindCellPtr(20, 20, 16);
	const double ExpectedBaseline = 1024.0 * (11.0 * 1e6 + 0.43e6);
	std::printf("  after OnChunkReady: waterCells=%d surface=%.1f bed=%.1f depth=%.1f | overrideCell=(%.0f, base %.0f) fullCell=%.0f surfCell=%.0f | ledger=%.0f (expected %.0f) err=%.4f fluent=%zu\n",
		Water, CW.SurfaceZ, CW.BedZ, CW.SurfaceZ - CW.BedZ, Ov->Volume, static_cast<double>(Ov->BaseVol), FullCell->Volume, SurfCell->Volume, Sim.Ledger.CurrentVolumeCm3, ExpectedBaseline - 600000.0, Sim.Ledger.GetError(), Sim.Fluent.size() + Sim.PendingFluent.size());
	CHECK(Water == 12 * 1024, "baseline water not materialised on chunk load (waterCells=%d)", Water);
	CHECK(std::fabs(CW.SurfaceZ - 1643.0) < 1e-6 && std::fabs(CW.BedZ - 500.0) < 1e-6, "surface/bed wrong after load");
	CHECK(std::fabs(Ov->Volume - OverrideVol) < 1e-6, "saved override not restored on chunk load (%.0f)", Ov->Volume);
	CHECK(std::fabs(Ov->BaseVol - 1e6) < 1e-3, "baseline of restored cell not refreshed (%.0f)", Ov->BaseVol);
	CHECK(FullCell->Volume == 1e6, "deep cell not full from baseline");
	CHECK(std::fabs(SurfCell->Volume - 430000.0) < 1e-3, "surface cell not at baseline fill");
	CHECK(std::fabs(Sim.Ledger.CurrentVolumeCm3 - (ExpectedBaseline - 600000.0)) < 1.0, "ledger current wrong after load");
	CHECK(std::fabs(Sim.Ledger.GetError()) < 1e-3, "ledger error %.4f after load", Sim.Ledger.GetError());
	CHECK(Sim.Fluent.size() + Sim.PendingFluent.size() < 4096, "too many fluent cells right after load (%zu): deep cells should stay dormant", Sim.Fluent.size() + Sim.PendingFluent.size());

	int32_t Steps = 0;
	RunUntilSleep(Sim, 20000, &Steps);
	Sim.ComputeCounts(Active, Water, Falls, Sleeping, ActiveCols);
	double MinS = 1e30, MaxS = -1e30, MeanS = 0.0;
	for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) { const double V = Sim.FindCellPtr(x, y, 16)->Volume; MinS = std::min(MinS, V); MaxS = std::max(MaxS, V); MeanS += V; }
	MeanS /= 1024.0;
	const double ExpectedMean = 430000.0 - 600000.0 / 1024.0;
	std::printf("  settled in %d steps: surface mean=%.1f (expected %.1f) spread=%.3f cm, overrideCell=%.0f, falls=%d, err=%.4f\n",
		Steps, MeanS, ExpectedMean, (MaxS - MinS) / 10000.0, Sim.FindCellPtr(10, 10, 10)->Volume, Falls, Sim.Ledger.GetError());
	CHECK(AllAsleep(Sim), "loaded lake did not settle");
	CHECK(std::fabs(MeanS - ExpectedMean) < 1500.0, "surface mean %.1f off %.1f", MeanS, ExpectedMean);
	CHECK((MaxS - MinS) / 10000.0 < 32.0 * 0.05 + 0.1, "surface spread too large (%.2f cm)", (MaxS - MinS) / 10000.0);
	CHECK(Sim.FindCellPtr(10, 10, 10)->Volume > 1e6 - 1000.0, "deep override cell did not refill to full");
	CHECK(Sim.FindCellPtr(20, 20, 7)->Volume > 1e6 - 500.0, "deep full cell lost water");
	CHECK(Falls == 0, "spurious waterfall flags");
	CHECK(std::fabs(Sim.Ledger.GetError()) < 1e-3, "ledger error %.4f after settling", Sim.Ledger.GetError());
}

int main()
{
	std::printf("ExoWaterSimCore harness\n");
	TestPitNextToStream();
	TestBoundaryOutflow();
	TestDam();
	TestLongChannel();
	TestCaveShaft();
	TestBasinAndDeterminism();
	TestGravityAndBarrierDisplacement();
	TestPerformance();
	TestColumnRangeMath();
	TestDeepLakeLowTerrain();
	TestDeepLakeBoundary();
	TestProvisionalActivationAndSavedOverride();
	TestDeepLakePerformance();
	std::printf("\n==== %s (%d failure(s)) ====\n", GFailures == 0 ? "ALL TESTS PASSED" : "FAILURES", GFailures);
	return GFailures == 0 ? 0 : 1;
}
