// ExoWorld Stage 5 — per-structure ISM actor + shared visual asset helpers (Agent GRID).
#include "Construction/ExoStructureActor.h"
#include "Construction/ExoConVisuals.h"
#include "Construction/ExoBlockMerge.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoStructureOps.h"
#include "Construction/ExoVehiclePhysics.h"
#include "Core/ExoLog.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "Math/RotationMatrix.h"
#include "Misc/PackageName.h"

#include <cmath>

// ============================================================================ ExoConVisuals
namespace ExoConVisuals
{
	const TCHAR* const FrameMaterialAssetPath = TEXT("/Game/Construction/Materials/M_Con_FrameGhost.M_Con_FrameGhost");
	const TCHAR* const PartialMaterialAssetPath = TEXT("/Game/Construction/Materials/M_Con_GreyClay.M_Con_GreyClay");
	const TCHAR* const DefaultMeshAssetPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* const DefaultMaterialAssetPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");

	UStaticMesh* GetFallbackCubeMesh()
	{
		return LoadMeshAsset(DefaultMeshAssetPath);
	}

	UMaterialInterface* GetFallbackMaterial()
	{
		return LoadMaterialAsset(DefaultMaterialAssetPath);
	}

	bool IsConstructionFamily(EExoBlockFamily Family)
	{
		// Block, Wall, Floor, Ceiling, Corner, Stairs, Slope, Frame, Pipe -> authored inside a 1 m cube cell.
		// Stage 5.8: Glass (glass_block / glass_wall) is authored in the same 1 m cell (scaled by grid cell size).
		// Stage 6.0: Plate, Door, GarageDoor, Window are authored in 1 m cell units (1x1x1 / 1x1x2 / 3x1x3 cells) and scale
		// with the grid cell size like the other construction blocks. Mech devices (Rotor/Piston/Hinge) are functional
		// 1 m devices -> scale 1.
		return static_cast<uint8>(Family) <= static_cast<uint8>(EExoBlockFamily::Pipe) || Family == EExoBlockFamily::Glass
			|| Family == EExoBlockFamily::Plate || Family == EExoBlockFamily::Door || Family == EExoBlockFamily::GarageDoor
			|| Family == EExoBlockFamily::Window;
	}

	float MeshScaleForDef(const FExoBlockDef& Def, int32 GridKind)
	{
		// Stage 5.6: wheel / track blocks are authored at physical size in cm (D = VehicleSizeBlocks * 100 cm on both grids,
		// the occupied cell box is also D cm on both grids) -> scale 1 like the functional devices.
		if (Def.Family == EExoBlockFamily::Wheel || Def.Family == EExoBlockFamily::Track)
		{
			return 1.0f;
		}
		return IsConstructionFamily(Def.Family) ? ExoGrid::CellCm(GridKind) / 100.0f : 1.0f;
	}

	FString ResolveAssetPath(const FString& Path)
	{
		if (Path.IsEmpty())
		{
			return FString();
		}
		if (Path.Contains(TEXT(".")))
		{
			return Path;
		}
		FString Base = Path;
		int32 Slash = INDEX_NONE;
		if (Base.FindLastChar(TEXT('/'), Slash))
		{
			Base = Base.Mid(Slash + 1);
		}
		return Path + TEXT(".") + Base;
	}

	template <typename T>
	static T* LoadAssetChecked(const FString& Path)
	{
		if (Path.IsEmpty())
		{
			return nullptr;
		}
		const FString Full = ResolveAssetPath(Path);
		T* Obj = LoadObject<T>(nullptr, *Full, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!Obj && Full != Path)
		{
			Obj = LoadObject<T>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		return Obj;
	}

	UStaticMesh* LoadMeshAsset(const FString& Path)
	{
		return LoadAssetChecked<UStaticMesh>(Path);
	}

	UMaterialInterface* LoadMaterialAsset(const FString& Path)
	{
		return LoadAssetChecked<UMaterialInterface>(Path);
	}
}

// ============================================================================ AExoStructureActor
namespace
{
	FORCEINLINE FIntVector SafeSize(const FIntVector& Size)
	{
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}

	FORCEINLINE uint32 HashInt(int32 V)
	{
		return GetTypeHash(V);
	}

	/** Visual signature: identical hash means the ISM instances would be identical (blocks, cells, stages, rotations, lattice). */
	uint32 ComputeVisualHash(const FExoStructure& S)
	{
		uint32 H = HashInt(S.Id);
		H = HashCombine(H, HashInt(static_cast<int32>(S.GridKind)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.OriginCm.X) * 10.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.OriginCm.Y) * 10.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.OriginCm.Z) * 10.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.X) * 1000.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.Y) * 1000.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.Z) * 1000.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.W) * 1000.0f)));
		H = HashCombine(H, HashInt(S.Blocks.Num()));
		for (const FExoBlockInstance& B : S.Blocks)
		{
			H = HashCombine(H, GetTypeHash(B.DefId));
			H = HashCombine(H, HashInt(B.Cell.X));
			H = HashCombine(H, HashInt(B.Cell.Y));
			H = HashCombine(H, HashInt(B.Cell.Z));
			H = HashCombine(H, HashInt(static_cast<int32>(B.Progress)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.X) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.Y) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.Z) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.W) * 1000.0f)));
			// Stage 6.0: door / garage door open state (Block.bEnabled, false = open) drives the leaf animation.
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (Def && (Def->Family == EExoBlockFamily::Door || Def->Family == EExoBlockFamily::GarageDoor))
			{
				H = HashCombine(H, HashInt(B.bEnabled ? 1 : 0));
			}
		}
		return H;
	}

	/**
	 * Stage 6.0: joint topology signature for the actor (groups, parents, joint blocks, pivots, rest axes, moving sets).
	 * The joint pose (angle / extension / speeds) is deliberately NOT part of it: pose changes refresh the per-group sync
	 * baselines (RefreshJointSyncState) and never rebuild the ISMs, while Axis / layout changes force a full rebuild.
	 */
	uint32 HashJointGraph(const ExoJoints::FExoJointGraph& G)
	{
		uint32 H = HashInt(G.Groups.Num());
		H = HashCombine(H, HashInt(G.bHasActiveJoint ? 1 : 0));
		for (int32 g = 0; g < G.Groups.Num(); ++g)
		{
			const ExoJoints::FExoJointGroup& Grp = G.Groups[g];
			H = HashCombine(H, HashInt(Grp.JointBlock));
			H = HashCombine(H, HashInt(Grp.ParentGroup));
			H = HashCombine(H, HashInt(static_cast<int32>(Grp.Kind)));
			H = HashCombine(H, HashInt(Grp.bFlip ? 1 : 0));
			H = HashCombine(H, HashInt(Grp.bHasHead ? 1 : 0));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(Grp.PivotLocalCm.X) * 10.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(Grp.PivotLocalCm.Y) * 10.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(Grp.PivotLocalCm.Z) * 10.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(Grp.AxisLocal.X) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(Grp.AxisLocal.Y) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(Grp.AxisLocal.Z) * 1000.0f)));
			H = HashCombine(H, HashInt(Grp.MovingBlocks.Num()));
			for (const int32 B : Grp.MovingBlocks)
			{
				H = HashCombine(H, HashInt(B));
			}
		}
		for (int32 i = 0; i < G.BlockJoint.Num(); ++i)
		{
			H = HashCombine(H, HashInt(G.BlockJoint[i]));
		}
		for (int32 i = 0; i < G.BlockGroup.Num(); ++i)
		{
			H = HashCombine(H, HashInt(G.BlockGroup[i]));
		}
		return H;
	}

	// ======================================================================== Stage 6.0 door / garage leaf pose
	/** True for the Stage 6.0 animated door families. */
	bool IsDoorFamily(EExoBlockFamily Family)
	{
		return Family == EExoBlockFamily::Door || Family == EExoBlockFamily::GarageDoor;
	}

	/**
	 * Leaf pose in actor-local space (mesh authored in cell cm, leaf pivot conventions below):
	 *  - Door (1x1x2 cells, 100x100x200 cm): leaf mesh SM_Con_door_*_leaf has its pivot on the hinge axis (bottom of the
	 *    hinge edge); placed at block-local (9, 50, 5) cm and swung about local +Z by -100° * Open01 (swings aside).
	 *  - GarageDoor (3x1x3 cells, 300x100x300 cm): leaf mesh SM_Con_garage_door_leaf is authored in block-local cm
	 *    (panel spans Z 0..282 cm); opening rolls it up: Z scale 1 -> 0.08 anchored at the 282 cm lintel, sliding up by
	 *    92% of 282 cm while it collapses (sectional roll-up read).
	 * Base = FTransform(LocalRot, CellLocalCm, Scale) -> LocalRot yaws around the cell min corner like the frame mesh;
	 * leaf offsets are in mesh cm and therefore scaled by Base.Scale.
	 */
	FTransform ComputeDoorLeafTransform(const FVector& CellLocalCm, const FQuat& LocalRot, float Scale, bool bGarage, float Open01)
	{
		const FTransform Base(LocalRot, CellLocalCm, FVector(Scale));
		const double O = FMath::Clamp(static_cast<double>(Open01), 0.0, 1.0);
		if (bGarage)
		{
			const double H = 282.0;
			const double Sz = 1.0 - 0.92 * O;
			return FTransform(FQuat::Identity, FVector(0.0, 0.0, H * 0.92 * O), FVector(1.0, 1.0, Sz)) * Base;
		}
		const FQuat Swing(FVector(0.0, 0.0, 1.0), -FMath::DegreesToRadians(100.0 * O));
		return FTransform(Swing, FVector(9.0, 50.0, 5.0), FVector(1.0)) * Base;
	}

	// ======================================================================== Stage 5.6 vehicle parts (wheels & tracks)
	/** Shared track sub-part meshes (built by VEH-ASSETS in /Game/Construction/Meshes, cm, scale 1 on both grids). */
	const TCHAR* const TrackPadMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_trackpad");
	const TCHAR* const TrackRollerMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_trackroller");
	const TCHAR* const TrackSprocketMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_tracksprocket");
	const TCHAR* const TrackIdlerMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_trackidler");

	/**
	 * Track belt loop constants (block-local cm relative to the block min corner; X = forward/length, Y = width, Z = up).
	 * The belt centreline is a stadium in the XZ plane at y = W/2 (all constants live here so they are easy to tweak):
	 *   - x_s = XMargin, x_i = L - XMargin (sprocket / idler centres),
	 *   - sprocket centre z_s = ZBot + R_End, idler centre z_i = ZTop - R_End (both 50 cm with the defaults),
	 *   - bottom straight  x_i -> x_s at z = ZBot (ground-contact run, pads point down),
	 *   - rear semicircle  around (x_s, z_s), radius R_End, bottom -> rearmost -> top,
	 *   - top straight     x_s -> x_i at z = ZTop (pads point up),
	 *   - front semicircle around (x_i, z_i), radius R_End, top -> frontmost -> bottom.
	 * Loop length = 2 * (x_i - x_s) + 2 * pi * R_End (1x5: 1091.3 cm, 2x9: 1891.3 cm, 3x16: 3291.3 cm).
	 */
	struct FExoTrackLoop
	{
		double ZBot = 10.0;             // bottom run belt centreline height (cm)
		double ZTop = 90.0;             // top run belt centreline height (cm)
		double R_End = 40.0;            // belt centreline radius around the sprocket / idler (cm)
		double XMargin = 40.0;          // x_s = XMargin, x_i = L - XMargin (cm)
		double PadPitch = 24.0;         // SM_Con_trackpad link length along X (cm)
		double RollerRadius = 24.0;     // SM_Con_trackroller radius (cm)
		double SprocketRadius = 34.0;   // SM_Con_tracksprocket radius (cm)
		double IdlerRadius = 28.0;      // SM_Con_trackidler radius (cm)
		double DriveRadius = 40.0;      // belt drive radius: belt travel = WheelAngleRad * DriveRadius (physics: angle = distance / 0.40 m)
		double RollerInset = 60.0;      // first / last road roller inset from x_s / x_i (cm)
		double RollerTravelMin = -40.0; // Stage 5.9.4: visual clamp of RollerTravelCm (cm; physics range -50..+50, - = roller droops over a pit)
		double RollerTravelMax = 36.0;  // clamp of RollerTravelCm (cm; positive = roller pushed up into the belt)
	};

	const FExoTrackLoop& GetTrackLoop()
	{
		static const FExoTrackLoop Loop;
		return Loop;
	}

	/** Belt loop length (cm) for a track of physical length LengthCm. */
	double TrackLoopLength(const FExoTrackLoop& Loop, double LengthCm)
	{
		const double Xs = Loop.XMargin;
		const double Xi = FMath::Max(Xs + 1.0, LengthCm - Loop.XMargin);
		return 2.0 * (Xi - Xs) + 2.0 * PI * Loop.R_End;
	}

	/** Road roller count per track: length 5 -> 4, 9 -> 6, 16 -> 8 (clamped to the telemetry array). */
	int32 TrackRollerCount(int32 VehicleSizeBlocks)
	{
		int32 K = 8;
		if (VehicleSizeBlocks <= 5)
		{
			K = 4;
		}
		else if (VehicleSizeBlocks <= 9)
		{
			K = 6;
		}
		return FMath::Clamp(K, 1, ExoVeh::MaxTrackRollers);
	}

	/**
	 * Vehicle spin convention (used by wheels, road rollers, sprocket and idler):
	 *   UE coordinates are X forward, Y right, Z up (left-handed). A quaternion rotation about +Y by a positive angle a
	 *   maps +Z -> (+sin a, 0, cos a): the TOP of the wheel moves toward +X and the BOTTOM (-Z) toward -X. Positive
	 *   telemetry WheelAngleRad means "rolling forward" (chassis moving +X), so the spin quaternion about the axle (+Y)
	 *   takes WheelAngleRad as-is:
	 *     SpinQuat.RotateVector(FVector(0,0, 1)).X > 0  and  SpinQuat.RotateVector(FVector(0,0,-1)).X < 0  for small +a.
	 * Steering is the OUTER rotation about local +Z: negative yaw for positive SteerDeg (+ = turn LEFT: rolling
	 * direction turns from +X toward -Y; in UE a positive yaw about +Z turns +X toward +Y = right, so left = negative).
	 */
	FQuat VehicleSpinQuat(double AngleRad)
	{
		return FQuat(FVector(0.0, 1.0, 0.0), AngleRad);
	}

	/** One-time sanity check of the spin sign convention (logs an error if the assumption ever breaks). */
	void VerifyVehicleSpinConventionOnce()
	{
		static bool bChecked = false;
		if (bChecked)
		{
			return;
		}
		bChecked = true;
		const FQuat Q = VehicleSpinQuat(0.01);
		const bool bOk = Q.RotateVector(FVector(0.0, 0.0, 1.0)).X > 0.0 && Q.RotateVector(FVector(0.0, 0.0, -1.0)).X < 0.0;
		if (!bOk)
		{
			UE_LOG(LogExoWorld, Error, TEXT("ExoVehActor: vehicle spin sign check failed (top of wheel must move +X for positive WheelAngleRad)"));
		}
	}

	/**
	 * Dynamic wheel instance transform in structure-local cm (mesh SM_Con_wheel_*: origin = wheel centre, axle = Y, +X forward):
	 *   - neutral centre: (cell.X + R, cell.Y + R, cell.Z + R - RideHeightBlocks * 100)   (+ ride height = wheel hangs lower)
	 *   - vertical travel: z += clamp(TravelCm, -0.3R, +0.4R)                              (+ = wheel pushed up / compressed)
	 *   - rotation: BlockYaw * SteerQ(-SteerDeg about +Z) * SpinQ(WheelAngleRad about the wheel-local +Y axle) — block yaw
	 *     outer (Stage 5.6 hotfix #2: a yawed wheel block keeps its centre, axle Y turns with the block yaw), steer about
	 *     the vertical, spin about the (yawed/steered) wheel axle.
	 * Scale is 1: meshes are authored in cm (D = VehicleSizeBlocks * 100, R = D / 2).
	 */
	FTransform ComputeWheelTransform(const FVector& CellLocalCm, double DiameterCm, double RideHeightBlocks, const FExoVehicleBlockState& State, const FQuat& BlockYaw = FQuat::Identity)
	{
		const double R = DiameterCm * 0.5;
		// Stage 5.9.4: visual travel follows the physics suspension range exactly (Compression/Droop telemetry): a wheel hanging
		// over a pit droops to its full extension instead of stopping at the old cosmetic clamp.
		const double Travel = FMath::Clamp(static_cast<double>(State.TravelCm), -DiameterCm * ExoVeh::WheelMaxDroopFrac, DiameterCm * ExoVeh::WheelMaxCompressionFrac);
		const FVector Pos(CellLocalCm.X + R, CellLocalCm.Y + R, CellLocalCm.Z + R - RideHeightBlocks * 100.0 + Travel);
		const FQuat SteerQ(FVector(0.0, 0.0, 1.0), -FMath::DegreesToRadians(static_cast<double>(State.SteerDeg)));
		const FQuat SpinQ = VehicleSpinQuat(static_cast<double>(State.WheelAngleRad));
		return FTransform((BlockYaw.GetNormalized() * SteerQ * SpinQ).GetNormalized(), Pos, FVector::OneVector);
	}

	struct FExoTrackLoopPoint
	{
		FVector Pos = FVector::ZeroVector;     // XZ position relative to the block min corner (Y unused)
		FVector Tangent = FVector(1.0, 0.0, 0.0); // unit tangent in loop direction (increasing arc length s)
		FVector Normal = FVector(0.0, 0.0, 1.0);  // unit outward normal of the belt loop (+Z of a pad)
	};

	/**
	 * Evaluates the belt loop at arc length S (cm). The loop is traversed so that the bottom run moves toward -X when S
	 * increases: with phase = +WheelAngleRad * DriveRadius the ground-contact pads travel BACKWARD (-X) relative to the
	 * chassis for positive (forward rolling) WheelAngleRad, while the top run travels forward (+X) — the correct belt motion.
	 */
	FExoTrackLoopPoint EvaluateTrackLoop(const FExoTrackLoop& Loop, double Xs, double Xi, double S)
	{
		const double R = FMath::Max(1.0, Loop.R_End);
		const double Straight = FMath::Max(0.0, Xi - Xs);
		const double Arc = PI * R;
		const double LoopLen = 2.0 * Straight + 2.0 * Arc;
		double T = std::fmod(S, LoopLen);
		if (T < 0.0)
		{
			T += LoopLen;
		}
		FExoTrackLoopPoint Out;
		if (T < Straight)
		{
			// Bottom run: front (idler side) -> rear (sprocket side), moving -X; pads point down (-Z, ground side).
			Out.Pos = FVector(Xi - T, 0.0, Loop.ZBot);
			Out.Tangent = FVector(-1.0, 0.0, 0.0);
			Out.Normal = FVector(0.0, 0.0, -1.0);
		}
		else if (T < Straight + Arc)
		{
			// Rear semicircle around the sprocket: bottom -> rearmost (-X) -> top.
			const double Phi = (T - Straight) / R;
			const double ZS = Loop.ZBot + R;
			Out.Pos = FVector(Xs - R * FMath::Sin(Phi), 0.0, ZS - R * FMath::Cos(Phi));
			Out.Tangent = FVector(-FMath::Cos(Phi), 0.0, FMath::Sin(Phi));
			Out.Normal = FVector(-FMath::Sin(Phi), 0.0, -FMath::Cos(Phi));
		}
		else if (T < 2.0 * Straight + Arc)
		{
			// Top run: rear -> front, moving +X; pads point up (+Z).
			const double D = T - (Straight + Arc);
			Out.Pos = FVector(Xs + D, 0.0, Loop.ZTop);
			Out.Tangent = FVector(1.0, 0.0, 0.0);
			Out.Normal = FVector(0.0, 0.0, 1.0);
		}
		else
		{
			// Front semicircle around the idler: top -> frontmost (+X) -> bottom.
			const double Phi = (T - (2.0 * Straight + Arc)) / R;
			const double ZI = Loop.ZTop - R;
			Out.Pos = FVector(Xi + R * FMath::Sin(Phi), 0.0, ZI + R * FMath::Cos(Phi));
			Out.Tangent = FVector(FMath::Cos(Phi), 0.0, -FMath::Sin(Phi));
			Out.Normal = FVector(FMath::Sin(Phi), 0.0, FMath::Cos(Phi));
		}
		return Out;
	}

	/** Track pad instance: +X along the loop tangent, +Z outward, X scaled by actualPitch/24, Y by W/100, Z = 1. */
	FTransform ComputeTrackPadTransform(const FExoTrackLoop& Loop, double Xs, double Xi, double LoopLen, const FVector& CellLocalCm, double WidthCm, int32 PadIndex, int32 NumPads, double PhaseCm)
	{
		const double Pitch = LoopLen / static_cast<double>(FMath::Max(1, NumPads));
		double S = std::fmod(PhaseCm + static_cast<double>(PadIndex) * Pitch, LoopLen);
		if (S < 0.0)
		{
			S += LoopLen;
		}
		const FExoTrackLoopPoint P = EvaluateTrackLoop(Loop, Xs, Xi, S);
		const FQuat Rot = FRotationMatrix::MakeFromXZ(P.Tangent, P.Normal).ToQuat();
		const FVector Pos(CellLocalCm.X + P.Pos.X, CellLocalCm.Y + WidthCm * 0.5, CellLocalCm.Z + P.Pos.Z);
		const FVector Scale(Pitch / Loop.PadPitch, WidthCm / 100.0, 1.0);
		return FTransform(Rot, Pos, Scale);
	}

	/**
	 * Road roller instance: K rollers evenly spaced between x_s + 60 and x_i - 60, centre z = ZBot + 24 (sits on the inner
	 * belt) + clamp(RollerTravelCm, -12, +24), spin about Y by WheelAngleRad * (40 / 24), scale (1, W/100, 1).
	 */
	FTransform ComputeTrackRollerTransform(const FExoTrackLoop& Loop, double Xs, double Xi, const FVector& CellLocalCm, double WidthCm, int32 RollerIdx, int32 NumRollers, float TravelCm, float WheelAngleRad)
	{
		const double A = Xs + Loop.RollerInset;
		const double B = FMath::Max(A, Xi - Loop.RollerInset);
		const double Alpha = NumRollers > 1 ? static_cast<double>(RollerIdx) / static_cast<double>(NumRollers - 1) : 0.5;
		const double X = A + (B - A) * Alpha;
		const double Travel = FMath::Clamp(static_cast<double>(TravelCm), Loop.RollerTravelMin, Loop.RollerTravelMax);
		const FVector Pos(CellLocalCm.X + X, CellLocalCm.Y + WidthCm * 0.5, CellLocalCm.Z + Loop.ZBot + Loop.RollerRadius + Travel);
		const FQuat Rot = VehicleSpinQuat(static_cast<double>(WheelAngleRad) * (Loop.DriveRadius / Loop.RollerRadius));
		return FTransform(Rot, Pos, FVector(1.0, WidthCm / 100.0, 1.0));
	}

	/** Drive sprocket instance: at (x_s, W/2, z_s = ZBot + R_End), spin about Y by WheelAngleRad, scale (1, W/100, 1). */
	FTransform ComputeTrackSprocketTransform(const FExoTrackLoop& Loop, double Xs, const FVector& CellLocalCm, double WidthCm, float WheelAngleRad)
	{
		const FVector Pos(CellLocalCm.X + Xs, CellLocalCm.Y + WidthCm * 0.5, CellLocalCm.Z + Loop.ZBot + Loop.R_End);
		const FQuat Rot = VehicleSpinQuat(static_cast<double>(WheelAngleRad));
		return FTransform(Rot, Pos, FVector(1.0, WidthCm / 100.0, 1.0));
	}

	/** Idler instance: at (x_i, W/2, z_i = ZTop - R_End), spin about Y by WheelAngleRad * (40 / 28), scale (1, W/100, 1). */
	FTransform ComputeTrackIdlerTransform(const FExoTrackLoop& Loop, double Xi, const FVector& CellLocalCm, double WidthCm, float WheelAngleRad)
	{
		const FVector Pos(CellLocalCm.X + Xi, CellLocalCm.Y + WidthCm * 0.5, CellLocalCm.Z + Loop.ZTop - Loop.R_End);
		const FQuat Rot = VehicleSpinQuat(static_cast<double>(WheelAngleRad) * (Loop.DriveRadius / Loop.IdlerRadius));
		return FTransform(Rot, Pos, FVector(1.0, WidthCm / 100.0, 1.0));
	}

	/**
	 * Stage 5.9.4: track housing / frame instance transform (mesh SM_Con_trackframe_*, authored cell-space, pivot at the min
	 * corner, yawed about the cell box centre like the belt) shifted vertically by the RideHeight setting: + ride height lowers the
	 * WHOLE track assembly (frame + belt + rollers + sprocket + idler) by RideHeightBlocks * 100 cm, exactly like the wheels
	 * (ComputeWheelTransform) and the physics roller contact plane (TrackRollerLocal = cellMin - RideHeightCm).
	 */
	FTransform ComputeTrackFrameTransform(const FVector& CellLocalCm, const FVector& SizeLocalCm, const FQuat& LocalYaw, double RideHeightBlocks)
	{
		FTransform Xf = ExoGrid::PivotAboutCentre(CellLocalCm, SizeLocalCm, LocalYaw);
		Xf.AddToTranslation(FVector(0.0, 0.0, -RideHeightBlocks * 100.0));
		return Xf;
	}
}

AExoStructureActor::AExoStructureActor()
{
	// Stage 5.2: ticks only while the structure has wind turbine rotors (enabled in SyncFromStructure / disabled otherwise).
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);
}

void AExoStructureActor::BeginPlay()
{
	Super::BeginPlay();
}

void AExoStructureActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	for (UInstancedStaticMeshComponent* Ism : OwnedIsms)
	{
		if (IsValid(Ism))
		{
			Ism->ClearInstances();
		}
	}
	Rotors.Reset();
	RotorTargetSpeedByBlock.Reset();
	RotorCurrentSpeedByBlock.Reset();
	RotorAngleByBlock.Reset();
	ResetVehicleDynamicParts();
	ResetDoorLeaves();
	MissingVehicleMeshLogged.Reset();
	Super::EndPlay(EndPlayReason);
}

float AExoStructureActor::MeshScaleForBlock(const FExoBlockDef& Def, int32 GridKind)
{
	return ExoConVisuals::MeshScaleForDef(Def, GridKind);
}

float AExoStructureActor::ComputeRotorTargetSpeedRad(const FExoBlockDef& Def, const FExoBlockInstance& Block)
{
	if (Def.RotorMaxRadPerSec <= 0.0f)
	{
		return 0.0f;
	}
	const float OutW = (Block.IsComplete() && Block.bEnabled) ? FMath::Max(0.0f, Block.OutPowerW) : 0.0f;
	const float Denom = FMath::Max(1.0f, Def.PowerPeakW * 0.98f);
	const float Ratio = FMath::Clamp(OutW / Denom, 0.0f, 1.15f);
	return Def.RotorMaxRadPerSec * Ratio;
}

FTransform AExoStructureActor::ComputeRotorBaseTransform(const FExoBlockDef& Def, const FExoBlockInstance& Block, const FVector& CellLocalCm, float Scale)
{
	// UE's A * B applies A first, then B: the hub offset lives in block-local space (rotated by LocalRot, scaled by Scale).
	return FTransform(FQuat::Identity, Def.RotorOffsetCm) * FTransform(Block.LocalRot.GetNormalized(), CellLocalCm, FVector(Scale));
}

FTransform AExoStructureActor::ComputeRotorInstanceTransform(const FTransform& HubBaseXf, const FVector& Axis, float AngleRad)
{
	FVector UseAxis = Axis.GetSafeNormal();
	if (UseAxis.IsNearlyZero())
	{
		UseAxis = FVector(1.0, 0.0, 0.0);
	}
	return FTransform(FQuat(UseAxis, AngleRad), FVector::ZeroVector, FVector::OneVector) * HubBaseXf;
}

namespace
{
	/**
	 * Stage 5.8: critically damped scalar smoother (C1 continuous, no overshoot): moves Current toward Target with a
	 * velocity state InOutVel (units/s). A target updated at 10-25 Hz yields a smooth velocity curve on the client.
	 */
	double VehActorSmoothDamp(double Current, double Target, double& InOutVel, double SmoothTime, double MaxSpeed, double Dt)
	{
		SmoothTime = FMath::Max(0.0001, SmoothTime);
		const double Omega = 2.0 / SmoothTime;
		const double X = Omega * Dt;
		const double Exp = 1.0 / (1.0 + X + 0.48 * X * X + 0.235 * X * X * X);
		const double MaxChange = MaxSpeed * SmoothTime;
		const double Change = FMath::Clamp(Current - Target, -MaxChange, MaxChange);
		const double WorkTarget = Current - Change;
		const double Temp = (InOutVel + Omega * Change) * Dt;
		InOutVel = (InOutVel - Omega * Temp) * Exp;
		double Output = WorkTarget + (Change + Temp) * Exp;
		if ((Target - Current > 0.0) == (Output > Target))
		{
			Output = Target;
			InOutVel = (Output - Target) / FMath::Max(Dt, 1.0e-4);
		}
		return Output;
	}
}

void AExoStructureActor::SetMotionTarget(const FVector& TargetOrigin, const FQuat& TargetRotation, float LinearSpeedCmS, float AngularSpeedDegS)
{
	MotionTargetOrigin = TargetOrigin;
	MotionTargetRotation = TargetRotation.GetNormalized();
	MotionBaseOrigin = MotionTargetOrigin;
	MotionBaseRotation = MotionTargetRotation;
	MotionBaseLinVel = FVector::ZeroVector;
	MotionBaseAngVelRad = FVector::ZeroVector;
	MotionBaseTime = (GetWorld() != nullptr) ? GetWorld()->GetTimeSeconds() : 0.0;
	bMotionExtrapolate = false;
	bHasMotionTarget = true;
	MotionLinearSpeedCmS = FMath::Max(0.0f, LinearSpeedCmS);
	MotionAngularSpeedDegS = FMath::Max(0.0f, AngularSpeedDegS);
	const FVector CurrentLoc = GetActorLocation();
	const FQuat CurrentRot = GetActorQuat();
	// Snap when the target is far away (teleport / first sync / huge correction) instead of sliding across the map.
	if (FVector::DistSquared(CurrentLoc, MotionTargetOrigin) > FMath::Square(200.0))
	{
		SnapActorToTransform(MotionTargetOrigin, MotionTargetRotation);
		return;
	}
	const bool bDiffers = !CurrentLoc.Equals(MotionTargetOrigin, 0.05) || !CurrentRot.Equals(MotionTargetRotation, 1.0e-4f);
	if (bDiffers)
	{
		bMotionActive = true;
		SetActorTickEnabled(true);
	}
}

void AExoStructureActor::SetExtrapolatedMotionTarget(const FVector& Origin, const FQuat& Rotation, const FVector& LinearVelocityCmS, const FVector& AngularVelocityDegS)
{
	const FQuat RotN = Rotation.GetNormalized();
	if (Origin.ContainsNaN() || RotN.ContainsNaN())
	{
		return;
	}
	const FVector CurrentLoc = GetActorLocation();
	const FQuat CurrentRot = GetActorQuat();
	// Snap only on teleport-like jumps; normal packet corrections are absorbed by the critically damped smoother.
	const double AngErr = FQuat::Error(CurrentRot, RotN);
	if (FVector::DistSquared(CurrentLoc, Origin) > FMath::Square(200.0) || AngErr > 2.0)
	{
		SnapActorToTransform(Origin, RotN);
		MotionBaseOrigin = Origin;
		MotionBaseRotation = RotN;
		MotionBaseLinVel = LinearVelocityCmS.ContainsNaN() ? FVector::ZeroVector : LinearVelocityCmS;
		MotionBaseAngVelRad = AngularVelocityDegS.ContainsNaN() ? FVector::ZeroVector : AngularVelocityDegS * (PI / 180.0);
		MotionBaseTime = (GetWorld() != nullptr) ? GetWorld()->GetTimeSeconds() : 0.0;
		bMotionExtrapolate = true;
		return;
	}
	MotionBaseOrigin = Origin;
	MotionBaseRotation = RotN;
	MotionBaseLinVel = LinearVelocityCmS.ContainsNaN() ? FVector::ZeroVector : LinearVelocityCmS;
	MotionBaseAngVelRad = AngularVelocityDegS.ContainsNaN() ? FVector::ZeroVector : AngularVelocityDegS * (PI / 180.0);
	MotionBaseTime = (GetWorld() != nullptr) ? GetWorld()->GetTimeSeconds() : 0.0;
	bMotionExtrapolate = true;
	MotionTargetOrigin = Origin;
	MotionTargetRotation = RotN;
	bHasMotionTarget = true;
	MotionLinearSpeedCmS = static_cast<float>(MotionBaseLinVel.Size());
	MotionAngularSpeedDegS = FMath::RadiansToDegrees(static_cast<float>(MotionBaseAngVelRad.Size()));
	bMotionActive = true;
	if (!HasAnimatedParts())
	{
		SetActorTickEnabled(true);
	}
}

void AExoStructureActor::SnapActorToTransform(const FVector& InOrigin, const FQuat& InRotation)
{
	MotionTargetOrigin = InOrigin;
	MotionTargetRotation = InRotation.GetNormalized();
	MotionBaseOrigin = MotionTargetOrigin;
	MotionBaseRotation = MotionTargetRotation;
	MotionBaseLinVel = FVector::ZeroVector;
	MotionBaseAngVelRad = FVector::ZeroVector;
	MotionBaseTime = (GetWorld() != nullptr) ? GetWorld()->GetTimeSeconds() : 0.0;
	bMotionExtrapolate = false;
	bHasMotionTarget = true;
	bMotionActive = false;
	MotionSmoothVel = FVector::ZeroVector;
	MotionRotVel = FVector::ZeroVector;
	if (CachedWorldBounds.IsValid)
	{
		CachedWorldBounds += (MotionTargetOrigin - GetActorLocation());
	}
	SetActorTransform(FTransform(MotionTargetRotation, MotionTargetOrigin, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
	SetActorTickEnabled(HasAnimatedParts());
}

void AExoStructureActor::ApplyVehicleRuntime(const FExoStructure& S)
{
	// Normal bases (no animated wheel / track instances): nothing to copy or update and no tick is enabled — zero overhead.
	if (!HasVehicleParts())
	{
		return;
	}
	// Cache the telemetry + settings of every vehicle block this actor animates (keyed by block index, validated by def id).
	VehicleRuntimeByBlock.Reset();
	auto CacheBlock = [this, &S](int32 BlockIndex, FName DefId)
	{
		if (!S.Blocks.IsValidIndex(BlockIndex))
		{
			return;
		}
		const FExoBlockInstance& Block = S.Blocks[BlockIndex];
		if (Block.DefId != DefId || !Block.IsComplete())
		{
			return;
		}
		FExoVehicleRuntime& RT = VehicleRuntimeByBlock.Add(BlockIndex);
		RT.Settings = Block.Vehicle;
		RT.Settings.RideHeightBlocks = ExoVeh::ClampFieldValue(EExoVehicleField::RideHeight, Block.Vehicle.RideHeightBlocks);
		RT.State = Block.VehicleState;
	};
	for (const FExoWheelInstance& W : Wheels)
	{
		CacheBlock(W.BlockIndex, W.DefId);
	}
	for (const FExoTrackInstance& T : Tracks)
	{
		CacheBlock(T.BlockIndex, T.DefId);
	}
	// Apply immediately (no ISM rebuild): freshly built instances show the correct pose even before the next Tick,
	// and during normal play this is where new telemetry reaches the wheel / track instances.
	VehicleRuntimeStampTime = (GetWorld() != nullptr) ? GetWorld()->GetTimeSeconds() : 0.0;
	UpdateVehicleDynamicTransforms();
	if (!IsActorTickEnabled())
	{
		SetActorTickEnabled(true);
	}
}

void AExoStructureActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	if (Dt <= 0.0f)
	{
		return;
	}
	// Stage 5.4: interpolate toward the motion target of a moving dynamic structure (exponential ~12/s, snap > 200 cm).
	if (bMotionActive && bHasMotionTarget)
	{
		// Stage 5.9: dead-reckon the target from the last sync (origin/rotation + velocities integrated over the packet age).
		if (bMotionExtrapolate)
		{
			const double Now = (GetWorld() != nullptr) ? GetWorld()->GetTimeSeconds() : MotionBaseTime;
			const double Age = FMath::Clamp(Now - MotionBaseTime, 0.0, 0.30);
			MotionTargetOrigin = MotionBaseOrigin + MotionBaseLinVel * Age;
			const double AngSpeed = MotionBaseAngVelRad.Size();
			if (AngSpeed > 1.0e-6)
			{
				MotionTargetRotation = (FQuat(MotionBaseAngVelRad / AngSpeed, AngSpeed * Age) * MotionBaseRotation).GetNormalized();
			}
			else
			{
				MotionTargetRotation = MotionBaseRotation;
			}
		}
		const FVector CurrentLoc = GetActorLocation();
		const FQuat CurrentRot = GetActorQuat();
		if (FVector::DistSquared(CurrentLoc, MotionTargetOrigin) > FMath::Square(200.0))
		{
			SetActorTransform(FTransform(MotionTargetRotation, MotionTargetOrigin, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
			bMotionActive = false;
		}
		else
		{
			// Stage 5.8: critically damped smoothing (position + rotation) instead of a plain exponential lerp: the actor
			// velocity stays continuous across target updates (10-25 Hz), which removes the per-sync jerk of moving vehicles.
			const double SmoothTime = 0.05;
			FVector NewLoc;
			const double StepVec[3] = { MotionTargetOrigin.X - CurrentLoc.X, MotionTargetOrigin.Y - CurrentLoc.Y, MotionTargetOrigin.Z - CurrentLoc.Z };
			double Vel[3] = { MotionSmoothVel.X, MotionSmoothVel.Y, MotionSmoothVel.Z };
			double Out[3];
			for (int32 k = 0; k < 3; ++k)
			{
				Out[k] = VehActorSmoothDamp(0.0, StepVec[k], Vel[k], SmoothTime, 1.0e6, static_cast<double>(Dt));
			}
			MotionSmoothVel = FVector(Vel[0], Vel[1], Vel[2]);
			NewLoc = CurrentLoc + FVector(Out[0], Out[1], Out[2]);

			// World-space rotation step: shortest-arc error quaternion (target * current^-1) -> rotation vector -> smooth damp.
			FQuat QErr = (MotionTargetRotation * CurrentRot.Inverse()).GetNormalized();
			if (QErr.W < 0.0)
			{
				QErr = FQuat(-QErr.X, -QErr.Y, -QErr.Z, -QErr.W);
			}
			FVector Err = QErr.ToRotationVector();
			double RVel[3] = { MotionRotVel.X, MotionRotVel.Y, MotionRotVel.Z };
			double ROut[3];
			for (int32 k = 0; k < 3; ++k)
			{
				ROut[k] = VehActorSmoothDamp(0.0, Err[k], RVel[k], 0.045, 1.0e4, static_cast<double>(Dt));
			}
			MotionRotVel = FVector(RVel[0], RVel[1], RVel[2]);
			const FVector StepRot(ROut[0], ROut[1], ROut[2]);
			FQuat NewRot = CurrentRot;
			const double StepAngle = StepRot.Size();
			if (StepAngle > 1.0e-10)
			{
				NewRot = (FQuat(StepRot / StepAngle, StepAngle) * CurrentRot).GetNormalized();
			}
			// Safety: a huge rotation error (teleport-like reset) snaps instead of swinging through a weird axis.
			if (Err.Size() > 2.5)
			{
				NewRot = MotionTargetRotation;
				MotionRotVel = FVector::ZeroVector;
			}
			SetActorTransform(FTransform(NewRot, NewLoc, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
			if (CachedWorldBounds.IsValid)
			{
				CachedWorldBounds += (NewLoc - CurrentLoc);
			}
			const bool bLocDone = FVector::DistSquared(NewLoc, MotionTargetOrigin) < FMath::Square(0.05) && MotionSmoothVel.SizeSquared() < 4.0;
			const bool bRotDone = Err.Size() < 2.0e-4 && MotionRotVel.SizeSquared() < 1.0e-4;
			const bool bExtrapolating = bMotionExtrapolate && (MotionBaseLinVel.SizeSquared() > 4.0 || MotionBaseAngVelRad.SizeSquared() > 1.0e-4);
			if (bLocDone && bRotDone && !bExtrapolating)
			{
				SetActorTransform(FTransform(MotionTargetRotation, MotionTargetOrigin, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
				MotionSmoothVel = FVector::ZeroVector;
				MotionRotVel = FVector::ZeroVector;
				bMotionActive = false;
			}
		}
		if (!bMotionActive && !HasAnimatedParts())
		{
			SetActorTickEnabled(false);
		}
	}
	// Stage 5.9: animate wheels / tracks every rendered frame from the cached telemetry. Between telemetry pushes (client:
	// between 25 Hz VehicleSync packets) the wheel / sprocket angle is advanced by the last angular speed so spin is smooth.
	if (HasVehicleParts())
	{
		const double NowT = (GetWorld() != nullptr) ? GetWorld()->GetTimeSeconds() : 0.0;
		if ((NowT - VehicleRuntimeStampTime) > 0.012)
		{
			for (auto& It : VehicleRuntimeByBlock)
			{
				FExoVehicleRuntime& RT = It.Value;
				RT.State.WheelAngleRad += RT.State.WheelSpeedRadS * Dt;
			}
		}
		UpdateVehicleDynamicTransforms();
	}
	// Stage 6.0: door leaves swing / garage leaves roll up toward their target pose (bEnabled ? closed : open).
	if (DoorLeaves.Num() > 0)
	{
		UpdateDoorLeaves(Dt, /*bSnap*/ false);
	}
	// Stage 6.0 mechanisms: extrapolate joint poses between syncs and push them into the nested group components
	// (rotor / hinge heads, piston rods, whole moving subtrees incl. nested joints).
	if (JointGroups.Num() > 1)
	{
		UpdateJointGroups(Dt);
	}
	if (Rotors.Num() == 0)
	{
		if (!bDoorAnimating && !bMotionActive && JointGroups.Num() <= 1)
		{
			SetActorTickEnabled(false);
		}
		return;
	}
	// Exponential approach to the target angular speed with a ~1.5 s time constant.
	const float SmoothAlpha = 1.0f - FMath::Exp(-Dt / 1.5f);
	for (const FExoRotorInstance& R : Rotors)
	{
		UInstancedStaticMeshComponent* Ism = R.Ism.Get();
		if (!Ism || R.InstanceIndex < 0 || R.InstanceIndex >= Ism->GetInstanceCount())
		{
			continue;
		}
		float& CurrentSpeed = RotorCurrentSpeedByBlock.FindOrAdd(R.BlockIndex);
		const float TargetSpeed = RotorTargetSpeedByBlock.FindRef(R.BlockIndex);
		CurrentSpeed = FMath::Lerp(CurrentSpeed, TargetSpeed, SmoothAlpha);
		float& Angle = RotorAngleByBlock.FindOrAdd(R.BlockIndex);
		Angle = FMath::Fmod(Angle + CurrentSpeed * Dt, 2.0f * PI);
		if (Angle < 0.0f)
		{
			Angle += 2.0f * PI;
		}
		// Spin around the rotor's local axis in the hub frame: Spin(Axis, Angle) is the child of the hub base transform.
		const FTransform Xf = ComputeRotorInstanceTransform(R.BaseXf, R.Axis, Angle);
		Ism->UpdateInstanceTransform(R.InstanceIndex, Xf, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ false);
	}
}

UStaticMesh* AExoStructureActor::GetMesh(const FString& Path)
{
	if (Path.IsEmpty())
	{
		return nullptr;
	}
	if (TObjectPtr<UStaticMesh>* Found = MeshRefs.Find(Path))
	{
		return Found->Get();
	}
	UStaticMesh* Mesh = ExoConVisuals::LoadMeshAsset(Path);
	if (Mesh)
	{
		MeshRefs.Add(Path, Mesh);
	}
	return Mesh;
}

UMaterialInterface* AExoStructureActor::GetMaterial(const FString& Path)
{
	if (Path.IsEmpty())
	{
		return nullptr;
	}
	if (TObjectPtr<UMaterialInterface>* Found = MatRefs.Find(Path))
	{
		return Found->Get();
	}
	UMaterialInterface* Mat = ExoConVisuals::LoadMaterialAsset(Path);
	if (Mat)
	{
		MatRefs.Add(Path, Mat);
	}
	return Mat;
}

UInstancedStaticMeshComponent* AExoStructureActor::GetOrCreateIsm(const FString& MeshPath, const FString& MaterialPath, bool bCollision, bool bFrameStyle, bool bNoShadow)
{
	const FString Key = FString::Printf(TEXT("%s|%s|%d|%d|%d"), *MeshPath, *MaterialPath, bCollision ? 1 : 0, bFrameStyle ? 1 : 0, bNoShadow ? 1 : 0);
	if (UInstancedStaticMeshComponent** Found = IsmByKey.Find(Key))
	{
		return *Found;
	}

	UStaticMesh* Mesh = GetMesh(MeshPath);
	if (!Mesh)
	{
		// Missing construction asset (e.g. registry points at content not imported yet): use the cube fallback.
		Mesh = ExoConVisuals::GetFallbackCubeMesh();
		if (!Mesh)
		{
			return nullptr;
		}
	}

	UInstancedStaticMeshComponent* Ism = NewObject<UInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
	if (!Ism)
	{
		return nullptr;
	}
	Ism->SetMobility(EComponentMobility::Movable);
	Ism->SetStaticMesh(Mesh);
	// Stage 5.8: complete glass ISMs do not cast shadows (light passes through glass; avoids opaque VSM shadows),
	// while keeping solid QueryAndPhysics collision below.
	const bool bCastShadow = !bFrameStyle && !bNoShadow;
	Ism->SetCastShadow(bCastShadow);
	Ism->bCastDynamicShadow = bCastShadow;
	Ism->SetGenerateOverlapEvents(false);
	Ism->SetCanEverAffectNavigation(false);
	Ism->bDisableCollision = !bCollision;

	if (bCollision)
	{
		// Complete & partial blocks: solid world-static colliders (ray aim, mallet trace, player walking).
		Ism->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Ism->SetCollisionObjectType(ECC_WorldStatic);
		Ism->SetCollisionResponseToAllChannels(ECR_Block);
	}
	else
	{
		// Frames (Progress 0) are walk-through / non-blocking.
		Ism->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Ism->SetCollisionResponseToAllChannels(ECR_Ignore);
	}

	if (!MaterialPath.IsEmpty())
	{
		UMaterialInterface* Mat = GetMaterial(MaterialPath);
		if (!Mat)
		{
			Mat = ExoConVisuals::GetFallbackMaterial();
		}
		if (Mat)
		{
			const int32 NumSlots = FMath::Max(1, Mesh->GetStaticMaterials().Num());
			for (int32 Slot = 0; Slot < NumSlots; ++Slot)
			{
				Ism->SetMaterial(Slot, Mat);
			}
		}
	}

	Ism->SetupAttachment(Root);
	AddInstanceComponent(Ism);
	Ism->RegisterComponent();
	Ism->SetVisibility(false);

	IsmByKey.Add(Key, Ism);
	OwnedIsms.Add(Ism);
	return Ism;
}

// ============================================================================ Stage 5.6 vehicle parts
bool AExoStructureActor::HasVehicleMesh(const FString& MeshPath)
{
	if (MeshPath.IsEmpty())
	{
		return false;
	}
	if (GetMesh(MeshPath))
	{
		return true;
	}
	if (!MissingVehicleMeshLogged.Contains(MeshPath))
	{
		MissingVehicleMeshLogged.Add(MeshPath);
		UE_LOG(LogExoWorld, Warning, TEXT("ExoVehActor: missing mesh %s (structure %d)"), *MeshPath, StructureId);
	}
	return false;
}

void AExoStructureActor::ResetVehicleDynamicParts()
{
	Wheels.Reset();
	Tracks.Reset();
	VehicleDynPads = 0;
	VehicleDynRollers = 0;
	VehicleDynSprockets = 0;
	VehicleDynIdlers = 0;
	VehicleRuntimeByBlock.Reset();
}

void AExoStructureActor::BuildWheelInstance(int32 BlockIdx, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FVector& CellLocalCm, int32& OutMissingMeshes)
{
	// Dynamic wheel = the complete wheel mesh (tire + rim + hub, origin at wheel centre, axle Y), never the fallback cube.
	const FString MeshPath = Def.MeshCompletePath;
	if (!HasVehicleMesh(MeshPath))
	{
		++OutMissingMeshes;
		return;
	}
	UInstancedStaticMeshComponent* Ism = GetOrCreateIsm(MeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ false);
	if (!Ism)
	{
		return;
	}
	FExoWheelInstance W;
	W.BlockIndex = BlockIdx;
	W.DefId = Block.DefId;
	W.Ism = Ism;
	W.CellLocalCm = CellLocalCm;
	W.DiameterCm = static_cast<float>(FMath::Max(1, Def.VehicleSizeBlocks) * 100);
	// Stage 5.6 hotfix #2: wheel blocks are yaw-rotatable (0/90/180/270). The wheel is a D x D x D cube, so its centre
	// (cell min + (R, R, R)) is the cell footprint centre and stays fixed under yaw; only the orientation turns.
	W.LocalYaw = ExoGrid::VehicleYawQuat(ExoGrid::YawStepsFromQuat(Block.LocalRot));
	// Neutral pose here; ApplyVehicleRuntime at the end of SyncFromStructure applies the real telemetry / ride height.
	const FExoVehicleBlockState Neutral;
	W.InstanceIndex = Ism->AddInstance(ComputeWheelTransform(CellLocalCm, static_cast<double>(W.DiameterCm), 0.0, Neutral, W.LocalYaw), /*bWorldSpace*/ false);
	Ism->SetVisibility(true);
	Wheels.Add(W);
}

void AExoStructureActor::BuildTrackInstance(int32 BlockIdx, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FVector& CellLocalCm, int32& OutMissingMeshes)
{
	const FExoTrackLoop& Loop = GetTrackLoop();
	FExoTrackInstance T;
	T.BlockIndex = BlockIdx;
	T.DefId = Block.DefId;
	T.CellLocalCm = CellLocalCm;
	T.LengthCm = static_cast<float>(FMath::Max(1, Def.VehicleSizeBlocks) * 100);
	T.WidthCm = static_cast<float>(FMath::Max(1, Def.VehicleWidthBlocks) * 100);
	// Stage 5.6 hotfix #2: the whole track rotates rigidly about its cell footprint centre by the block yaw
	// (track height = 1 structural cell; length/width are physical cm on both grids: LengthCm x WidthCm x 100).
	T.SizeLocalCm = FVector(T.LengthCm, T.WidthCm, 100.0);
	T.LocalYaw = ExoGrid::VehicleYawQuat(ExoGrid::YawStepsFromQuat(Block.LocalRot));
	// Stage 5.9.4: RideHeight lowers the whole track assembly (frame + belt + rollers + sprocket + idler) exactly like the wheels.
	const double RideBlocks0 = ExoVeh::ClampFieldValue(EExoVehicleField::RideHeight, Block.Vehicle.bInit ? Block.Vehicle.RideHeightBlocks : 0.0f);
	const FVector PartCell(CellLocalCm.X, CellLocalCm.Y, CellLocalCm.Z - RideBlocks0 * 100.0);
	T.LastRideHeightBlocks = static_cast<float>(RideBlocks0);
	auto ToTrackPart = [&T](const FTransform& Base)
	{
		return ExoGrid::TransformTrackPartAroundCentre(Base, T.CellLocalCm, T.SizeLocalCm, T.LocalYaw);
	};
	const double L = static_cast<double>(T.LengthCm);
	const double W = static_cast<double>(T.WidthCm);
	const double Xs = Loop.XMargin;
	const double Xi = FMath::Max(Xs + 1.0, L - Loop.XMargin);
	const double LoopLen = TrackLoopLength(Loop, L);

	// ---- housing / frame mesh: dynamic instance (was a static ISM instance in SyncFromStructure) so RideHeight can move it
	// together with the moving belt parts; yawed about the cell footprint centre.
	if (HasVehicleMesh(Def.VehicleMountMeshPath))
	{
		if (UInstancedStaticMeshComponent* FrameIsm = GetOrCreateIsm(Def.VehicleMountMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ false))
		{
			T.FrameIsm = FrameIsm;
			T.FrameIndex = FrameIsm->AddInstance(ComputeTrackFrameTransform(CellLocalCm, T.SizeLocalCm, T.LocalYaw, RideBlocks0), /*bWorldSpace*/ false);
			FrameIsm->SetVisibility(true);
		}
	}
	else
	{
		++OutMissingMeshes;
	}

	// ---- belt pads: N = round(LoopLen / pitch), spread evenly around the loop (actual pitch = LoopLen / N).
	const int32 NumPads = FMath::Max(1, FMath::RoundToInt(static_cast<float>(LoopLen / Loop.PadPitch)));
	if (HasVehicleMesh(TrackPadMeshPath))
	{
		if (UInstancedStaticMeshComponent* PadIsm = GetOrCreateIsm(TrackPadMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ false))
		{
			T.NumPads = NumPads;
			T.PadStart = PadIsm->GetInstanceCount();
			T.PadIsm = PadIsm;
			TArray<FTransform> PadXfs;
			PadXfs.Reserve(NumPads);
			for (int32 i = 0; i < NumPads; ++i)
			{
				PadXfs.Add(ToTrackPart(ComputeTrackPadTransform(Loop, Xs, Xi, LoopLen, PartCell, W, i, NumPads, 0.0)));
			}
			PadIsm->AddInstances(PadXfs, false, false);
			PadIsm->SetVisibility(true);
			VehicleDynPads += NumPads;
		}
	}
	else
	{
		++OutMissingMeshes;
	}

	// ---- road rollers: 4 / 6 / 8 for track lengths 5 / 9 / 16, neutral travel at build time.
	const int32 NumRollers = TrackRollerCount(Def.VehicleSizeBlocks);
	if (HasVehicleMesh(TrackRollerMeshPath))
	{
		if (UInstancedStaticMeshComponent* RollerIsm = GetOrCreateIsm(TrackRollerMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ false))
		{
			T.NumRollers = NumRollers;
			T.RollerStart = RollerIsm->GetInstanceCount();
			T.RollerIsm = RollerIsm;
			TArray<FTransform> RollerXfs;
			RollerXfs.Reserve(NumRollers);
			for (int32 i = 0; i < NumRollers; ++i)
			{
				RollerXfs.Add(ToTrackPart(ComputeTrackRollerTransform(Loop, Xs, Xi, PartCell, W, i, NumRollers, 0.0f, 0.0f)));
			}
			RollerIsm->AddInstances(RollerXfs, false, false);
			RollerIsm->SetVisibility(true);
			VehicleDynRollers += NumRollers;
		}
	}
	else
	{
		++OutMissingMeshes;
	}

	// ---- drive sprocket at the rear (x_s, W/2, ZBot + R_End).
	if (HasVehicleMesh(TrackSprocketMeshPath))
	{
		if (UInstancedStaticMeshComponent* SprocketIsm = GetOrCreateIsm(TrackSprocketMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ false))
		{
			T.SprocketIsm = SprocketIsm;
			T.SprocketIndex = SprocketIsm->AddInstance(ToTrackPart(ComputeTrackSprocketTransform(Loop, Xs, PartCell, W, 0.0f)), /*bWorldSpace*/ false);
			SprocketIsm->SetVisibility(true);
			++VehicleDynSprockets;
		}
	}
	else
	{
		++OutMissingMeshes;
	}

	// ---- idler at the front (x_i, W/2, ZTop - R_End).
	if (HasVehicleMesh(TrackIdlerMeshPath))
	{
		if (UInstancedStaticMeshComponent* IdlerIsm = GetOrCreateIsm(TrackIdlerMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ false))
		{
			T.IdlerIsm = IdlerIsm;
			T.IdlerIndex = IdlerIsm->AddInstance(ToTrackPart(ComputeTrackIdlerTransform(Loop, Xi, PartCell, W, 0.0f)), /*bWorldSpace*/ false);
			IdlerIsm->SetVisibility(true);
			++VehicleDynIdlers;
		}
	}
	else
	{
		++OutMissingMeshes;
	}

	Tracks.Add(T);
}

void AExoStructureActor::UpdateVehicleDynamicTransforms()
{
	const FExoVehicleBlockState Neutral; // used until the first telemetry arrives (wheel centre / track phase at zero)

	// ---- wheels: pose = steer * spin at (cell + R, cell + R, cell + R - rideHeight*100 + clamped travel)
	for (FExoWheelInstance& W : Wheels)
	{
		const FExoVehicleRuntime* RT = VehicleRuntimeByBlock.Find(W.BlockIndex);
		const FExoVehicleBlockState& State = RT ? RT->State : Neutral;
		const float Ride = RT ? RT->Settings.RideHeightBlocks : 0.0f;
		if (W.bHasApplied && W.LastAngleRad == State.WheelAngleRad && W.LastSteerDeg == State.SteerDeg && W.LastTravelCm == State.TravelCm && W.LastRideHeightBlocks == Ride)
		{
			continue;
		}
		UInstancedStaticMeshComponent* Ism = W.Ism.Get();
		if (!Ism || W.InstanceIndex < 0 || W.InstanceIndex >= Ism->GetInstanceCount())
		{
			continue;
		}
		const FTransform Xf = ComputeWheelTransform(W.CellLocalCm, static_cast<double>(W.DiameterCm), static_cast<double>(Ride), State, W.LocalYaw);
		Ism->UpdateInstanceTransform(W.InstanceIndex, Xf, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ false);
		W.LastAngleRad = State.WheelAngleRad;
		W.LastSteerDeg = State.SteerDeg;
		W.LastTravelCm = State.TravelCm;
		W.LastRideHeightBlocks = Ride;
		W.bHasApplied = true;
	}

	// ---- tracks: skip a whole track when neither its accumulated angle nor any roller travel changed
	const FExoTrackLoop& Loop = GetTrackLoop();
	for (FExoTrackInstance& T : Tracks)
	{
		const FExoVehicleRuntime* RT = VehicleRuntimeByBlock.Find(T.BlockIndex);
		const FExoVehicleBlockState& State = RT ? RT->State : Neutral;
		// Stage 5.9.4: RideHeight is part of the change key -> changing the slider in the pilot panel immediately re-poses the
		// whole track assembly (frame + pads + rollers + sprocket + idler).
		const float Ride = RT ? ExoVeh::ClampFieldValue(EExoVehicleField::RideHeight, RT->Settings.RideHeightBlocks) : 0.0f;
		bool bChanged = !T.bHasApplied || T.LastAngleRad != State.WheelAngleRad || T.LastRideHeightBlocks != Ride;
		for (int32 RollerIdx = 0; RollerIdx < T.NumRollers && !bChanged; ++RollerIdx)
		{
			bChanged = T.LastRollerTravelCm[RollerIdx] != State.RollerTravelCm[RollerIdx];
		}
		if (!bChanged)
		{
			continue;
		}
		// Stage 5.6 hotfix #2: every track sub-part is computed in the base (unrotated, min-corner) track frame and then
		// mapped about the cell footprint centre by the block yaw (rigid yawed belt loop / rollers / sprocket / idler).
		auto ToTrackPart = [&T](const FTransform& Base)
		{
			return ExoGrid::TransformTrackPartAroundCentre(Base, T.CellLocalCm, T.SizeLocalCm, T.LocalYaw);
		};
		const double L = static_cast<double>(T.LengthCm);
		const double W = static_cast<double>(T.WidthCm);
		const double Xs = Loop.XMargin;
		const double Xi = FMath::Max(Xs + 1.0, L - Loop.XMargin);
		const double LoopLen = TrackLoopLength(Loop, L);
		// Belt phase along the loop: +WheelAngleRad * 40 cm -> bottom run moves -X (backward) when rolling forward.
		const double Phase = std::fmod(static_cast<double>(State.WheelAngleRad) * Loop.DriveRadius, LoopLen);
		// Stage 5.9.4: vertical offset of the whole track assembly (cell-local cm): + RideHeight = track hangs lower, body sits higher.
		const FVector PartCell(T.CellLocalCm.X, T.CellLocalCm.Y, T.CellLocalCm.Z - static_cast<double>(Ride) * 100.0);

		// Housing / frame (dynamic instance created in BuildTrackInstance): same yaw-about-centre + RideHeight offset as the belt.
		if (UInstancedStaticMeshComponent* FrameIsm = T.FrameIsm.Get())
		{
			if (T.FrameIndex >= 0 && T.FrameIndex < FrameIsm->GetInstanceCount())
			{
				FrameIsm->UpdateInstanceTransform(T.FrameIndex, ComputeTrackFrameTransform(T.CellLocalCm, T.SizeLocalCm, T.LocalYaw, static_cast<double>(Ride)), false, true, false);
			}
		}

		// Belt pads (shared ISM across all tracks; PadStart = first instance of this track).
		if (UInstancedStaticMeshComponent* PadIsm = T.PadIsm.Get())
		{
			const int32 Count = PadIsm->GetInstanceCount();
			bool bAnyUpdated = false;
			for (int32 i = 0; i < T.NumPads; ++i)
			{
				const int32 Idx = T.PadStart + i;
				if (Idx < 0 || Idx >= Count)
				{
					continue;
				}
				const FTransform Xf = ToTrackPart(ComputeTrackPadTransform(Loop, Xs, Xi, LoopLen, PartCell, W, i, T.NumPads, Phase));
				PadIsm->UpdateInstanceTransform(Idx, Xf, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ false, /*bTeleport*/ false);
				bAnyUpdated = true;
			}
			if (bAnyUpdated)
			{
				PadIsm->MarkRenderStateDirty();
			}
		}

		// Road rollers: vertical travel per roller + spin (40 / 24 ratio).
		if (UInstancedStaticMeshComponent* RollerIsm = T.RollerIsm.Get())
		{
			const int32 Count = RollerIsm->GetInstanceCount();
			bool bAnyUpdated = false;
			for (int32 i = 0; i < T.NumRollers; ++i)
			{
				const int32 Idx = T.RollerStart + i;
				if (Idx < 0 || Idx >= Count)
				{
					continue;
				}
				const FTransform Xf = ToTrackPart(ComputeTrackRollerTransform(Loop, Xs, Xi, PartCell, W, i, T.NumRollers, State.RollerTravelCm[i], State.WheelAngleRad));
				RollerIsm->UpdateInstanceTransform(Idx, Xf, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ false, /*bTeleport*/ false);
				bAnyUpdated = true;
			}
			if (bAnyUpdated)
			{
				RollerIsm->MarkRenderStateDirty();
			}
		}

		// Drive sprocket (spins with WheelAngleRad) and idler (40 / 28 ratio).
		if (UInstancedStaticMeshComponent* SprocketIsm = T.SprocketIsm.Get())
		{
			if (T.SprocketIndex >= 0 && T.SprocketIndex < SprocketIsm->GetInstanceCount())
			{
				SprocketIsm->UpdateInstanceTransform(T.SprocketIndex, ToTrackPart(ComputeTrackSprocketTransform(Loop, Xs, PartCell, W, State.WheelAngleRad)), false, true, false);
			}
		}
		if (UInstancedStaticMeshComponent* IdlerIsm = T.IdlerIsm.Get())
		{
			if (T.IdlerIndex >= 0 && T.IdlerIndex < IdlerIsm->GetInstanceCount())
			{
				IdlerIsm->UpdateInstanceTransform(T.IdlerIndex, ToTrackPart(ComputeTrackIdlerTransform(Loop, Xi, PartCell, W, State.WheelAngleRad)), false, true, false);
			}
		}

		T.LastAngleRad = State.WheelAngleRad;
		T.LastRideHeightBlocks = Ride;
		for (int32 i = 0; i < ExoVeh::MaxTrackRollers; ++i)
		{
			T.LastRollerTravelCm[i] = State.RollerTravelCm[i];
		}
		T.bHasApplied = true;
	}
}

void AExoStructureActor::ClearAllInstances()
{
	for (UInstancedStaticMeshComponent* Ism : OwnedIsms)
	{
		if (IsValid(Ism))
		{
			Ism->ClearInstances();
			Ism->SetVisibility(false);
		}
	}
	TotalInstances = 0;
	bHasSyncedOnce = false;
	LastVisualHash = 0;
	Rotors.Reset();
	RotorTargetSpeedByBlock.Reset();
	RotorCurrentSpeedByBlock.Reset();
	RotorAngleByBlock.Reset();
	ResetVehicleDynamicParts();
	ResetDoorLeaves();
	ResetJointGroups();
	DoorOpenByBlock.Reset();
	MergedInstances = 0;
	bHasMotionTarget = false;
	bMotionActive = false;
	MotionSmoothVel = FVector::ZeroVector;
	MotionRotVel = FVector::ZeroVector;
	SetActorTickEnabled(false);
}

// ============================================================================ Stage 6.0 doors / garage doors
void AExoStructureActor::ResetDoorLeaves()
{
	for (UStaticMeshComponent* Comp : DoorLeafComponents)
	{
		if (IsValid(Comp))
		{
			Comp->DestroyComponent();
		}
	}
	DoorLeafComponents.Reset();
	DoorLeaves.Reset();
	bDoorAnimating = false;
}

void AExoStructureActor::BuildDoorLeaf(int32 BlockIdx, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FVector& CellLocalCm, float Scale)
{
	// Leaf mesh convention: "<pkg>/<name>.<object>" -> "<pkg>/<name>_leaf.<object>_leaf" (SM_Con_door_wood_leaf,
	// SM_Con_door_metal_leaf, SM_Con_garage_door_leaf). The old Replace("." -> "_leaf.") left the object name unchanged
	// ("...SM_Con_door_wood_leaf.SM_Con_door_wood"), so the leaf assets never resolved; rename package AND object, and
	// handle package-only paths by appending "_leaf".
	FString LeafPath = Def.MeshCompletePath;
	if (!LeafPath.IsEmpty())
	{
		if (LeafPath.Contains(TEXT(".")))
		{
			LeafPath.ReplaceInline(TEXT("."), TEXT("_leaf."));
			LeafPath += TEXT("_leaf");
		}
		else
		{
			LeafPath += TEXT("_leaf");
		}
	}
	UStaticMesh* LeafMesh = GetMesh(LeafPath);
	if (!LeafMesh)
	{
		if (!MissingVehicleMeshLogged.Contains(LeafPath))
		{
			MissingVehicleMeshLogged.Add(LeafPath);
			UE_LOG(LogExoWorld, Warning, TEXT("ExoBlockActor: missing door leaf mesh %s (structure %d)"), *LeafPath, StructureId);
		}
		return;
	}
	UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(this, NAME_None, RF_Transient);
	if (!Comp)
	{
		return;
	}
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetStaticMesh(LeafMesh);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	Comp->SetCollisionObjectType(ECC_WorldStatic);
	Comp->SetCollisionResponseToAllChannels(ECR_Block);
	Comp->SetupAttachment(Root);
	Comp->RegisterComponent();
	Comp->SetVisibility(true);
	DoorLeafComponents.Add(Comp);

	FDoorLeaf L;
	L.BlockIndex = BlockIdx;
	L.DefId = Block.DefId;
	L.bGarage = Def.Family == EExoBlockFamily::GarageDoor;
	L.CellLocalCm = CellLocalCm;
	L.LocalRot = Block.LocalRot.GetNormalized();
	L.Scale = Scale;
	// Server state: Block.bEnabled == false -> open.
	L.Target01 = Block.bEnabled ? 0.0f : 1.0f;
	const float* Prev = DoorOpenByBlock.Find(BlockIdx);
	L.Open01 = Prev ? *Prev : L.Target01; // first build: start at the authoritative pose (no spurious animation)
	L.bHasApplied = false;
	L.bCollisionOn = true;
	DoorLeaves.Add(L);
	// Live QA fix: a freshly created leaf component sits at identity (actor origin) until UpdateDoorLeaves applies its
	// pose, and after a rebuild the leaf may already equal its target (e.g. a closed door re-created when another block
	// changed) so nothing would ever enable the tick -> the leaf stayed at identity / never animated. Always arm the
	// tick for at least one frame: UpdateDoorLeaves applies the pose + collision once and clears the flag when idle.
	bDoorAnimating = true;
}

void AExoStructureActor::UpdateDoorLeaves(float Dt, bool bSnap)
{
	if (bSnap)
	{
		bDoorAnimating = false;
	}
	bool bAnyMoving = false;
	for (int32 i = 0; i < DoorLeaves.Num(); ++i)
	{
		FDoorLeaf& L = DoorLeaves[i];
		UStaticMeshComponent* Comp = DoorLeafComponents.IsValidIndex(i) ? DoorLeafComponents[i].Get() : nullptr;
		if (!Comp)
		{
			continue;
		}
		bool bMoved = false;
		if (bSnap)
		{
			L.Open01 = L.Target01;
			bMoved = true;
		}
		else if (!FMath::IsNearlyEqual(L.Open01, L.Target01, 0.0005f))
		{
			// Door: full swing in ~0.35 s; garage door: roll-up in ~1.0 s.
			const float Speed = L.bGarage ? 1.0f : 2.86f;
			L.Open01 = FMath::FInterpConstantTo(L.Open01, L.Target01, Dt, Speed);
			bMoved = true;
			bAnyMoving = true;
		}
		if (bMoved || !L.bHasApplied)
		{
			const FTransform Xf = ComputeDoorLeafTransform(L.CellLocalCm, L.LocalRot, L.Scale, L.bGarage, L.Open01);
			Comp->SetRelativeTransform(Xf);
			// Leaf blocks the doorway only while (nearly) closed; open leaf swings aside with collision off.
			const bool bCollide = L.Open01 < 0.25f;
			if (!L.bHasApplied || bCollide != L.bCollisionOn)
			{
				Comp->SetCollisionEnabled(bCollide ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
				L.bCollisionOn = bCollide;
			}
			L.bHasApplied = true;
			DoorOpenByBlock.Add(L.BlockIndex, L.Open01);
		}
	}
	bDoorAnimating = bAnyMoving;
}

// ============================================================================ Stage 6.0 mechanisms (joints): rendering
void AExoStructureActor::ResetJointGroups()
{
	for (auto It = IsmByKey.CreateIterator(); It; ++It)
	{
		if (It.Key().StartsWith(TEXT("JG")))
		{
			It.RemoveCurrent();
		}
	}
	for (UInstancedStaticMeshComponent* Ism : JointGroupIsms)
	{
		if (IsValid(Ism))
		{
			OwnedIsms.Remove(Ism);
			Ism->ClearInstances();
			Ism->DestroyComponent();
		}
	}
	JointGroupIsms.Reset();
	for (USceneComponent* Comp : JointGroupComps)
	{
		if (IsValid(Comp))
		{
			Comp->DestroyComponent();
		}
	}
	JointGroupComps.Reset();
	JointGroups.Reset();
	JointGroupOrder.Reset();
	BlockJointGroup.Reset();
	BlockJointOwnGroup.Reset();
	JointGroupCount = 0;
	JointHeadInstances = 0;
}

UInstancedStaticMeshComponent* AExoStructureActor::GetOrCreateJointGroupIsm(int32 GroupIndex, const FString& MeshPath, const FString& MaterialPath, bool bCollision, bool bFrameStyle, bool bNoShadow)
{
	if (!JointGroupComps.IsValidIndex(GroupIndex) || !IsValid(JointGroupComps[GroupIndex]))
	{
		return nullptr;
	}
	const FString Key = FString::Printf(TEXT("JG%d|%s|%s|%d|%d|%d"), GroupIndex, *MeshPath, *MaterialPath, bCollision ? 1 : 0, bFrameStyle ? 1 : 0, bNoShadow ? 1 : 0);
	if (UInstancedStaticMeshComponent** Found = IsmByKey.Find(Key))
	{
		if (IsValid(*Found))
		{
			return *Found;
		}
	}
	UStaticMesh* Mesh = GetMesh(MeshPath);
	if (!Mesh)
	{
		Mesh = ExoConVisuals::GetFallbackCubeMesh();
		if (!Mesh)
		{
			return nullptr;
		}
	}
	UInstancedStaticMeshComponent* Ism = NewObject<UInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
	if (!Ism)
	{
		return nullptr;
	}
	Ism->SetMobility(EComponentMobility::Movable);
	Ism->SetStaticMesh(Mesh);
	const bool bCastShadow = !bFrameStyle && !bNoShadow;
	Ism->SetCastShadow(bCastShadow);
	Ism->bCastDynamicShadow = bCastShadow;
	Ism->SetGenerateOverlapEvents(false);
	Ism->SetCanEverAffectNavigation(false);
	Ism->bDisableCollision = !bCollision;
	if (bCollision)
	{
		Ism->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Ism->SetCollisionObjectType(ECC_WorldStatic);
		Ism->SetCollisionResponseToAllChannels(ECR_Block);
	}
	else
	{
		Ism->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Ism->SetCollisionResponseToAllChannels(ECR_Ignore);
	}
	if (!MaterialPath.IsEmpty())
	{
		UMaterialInterface* Mat = GetMaterial(MaterialPath);
		if (!Mat)
		{
			Mat = ExoConVisuals::GetFallbackMaterial();
		}
		if (Mat)
		{
			const int32 NumSlots = FMath::Max(1, Mesh->GetStaticMaterials().Num());
			for (int32 Slot = 0; Slot < NumSlots; ++Slot)
			{
				Ism->SetMaterial(Slot, Mat);
			}
		}
	}
	Ism->SetupAttachment(JointGroupComps[GroupIndex]);
	AddInstanceComponent(Ism);
	Ism->RegisterComponent();
	Ism->SetVisibility(false);
	IsmByKey.Add(Key, Ism);
	OwnedIsms.Add(Ism);
	JointGroupIsms.Add(Ism);
	return Ism;
}

void AExoStructureActor::BuildJointGroups(const FExoStructure& S)
{
	JointGroupCount = 0;
	JointHeadInstances = 0;
	BlockJointGroup.Init(0, S.Blocks.Num());
	BlockJointOwnGroup.Init(INDEX_NONE, S.Blocks.Num());
	ExoJoints::FExoJointGraph Graph;
	ExoJoints::BuildGraph(S, Graph);
	LastJointTopologyHash = HashJointGraph(Graph);
	if (!Graph.bHasActiveJoint || Graph.Groups.Num() < 2)
	{
		return;
	}
	JointGroups.SetNum(Graph.Groups.Num());
	JointGroupComps.SetNum(Graph.Groups.Num());
	// 1) scene components (all created & registered first, attachment resolved below so parent order does not matter)
	for (int32 g = 1; g < Graph.Groups.Num(); ++g)
	{
		USceneComponent* Comp = NewObject<USceneComponent>(this, NAME_None, RF_Transient);
		if (!Comp)
		{
			continue;
		}
		Comp->SetMobility(EComponentMobility::Movable);
		AddInstanceComponent(Comp);
		Comp->RegisterComponent();
		JointGroupComps[g] = Comp;
	}
	// 2) attach to parent group component (rest pose = identity relative transform)
	for (int32 g = 1; g < Graph.Groups.Num(); ++g)
	{
		if (!JointGroupComps[g])
		{
			continue;
		}
		const ExoJoints::FExoJointGroup& Grp = Graph.Groups[g];
		USceneComponent* ParentComp = (Grp.ParentGroup > 0 && JointGroupComps.IsValidIndex(Grp.ParentGroup) && JointGroupComps[Grp.ParentGroup]) ? JointGroupComps[Grp.ParentGroup].Get() : Root.Get();
		if (!ParentComp)
		{
			ParentComp = Root.Get();
		}
		if (ParentComp)
		{
			JointGroupComps[g]->AttachToComponent(ParentComp, FAttachmentTransformRules::KeepRelativeTransform);
		}
		FJointGroupVisual& JG = JointGroups[g];
		JG = FJointGroupVisual();
		JG.GroupIndex = g;
		JG.ParentGroup = Grp.ParentGroup;
		JG.JointBlock = Grp.JointBlock;
		JG.Kind = Grp.Kind;
		JG.PivotLocalCm = Grp.PivotLocalCm;
		JG.AxisLocal = Grp.AxisLocal;
		const FExoBlockInstance& JB = S.Blocks[Grp.JointBlock];
		const bool bPiston = (Grp.Kind == ExoJoints::EExoJointKind::Piston);
		JG.SyncedPos = bPiston ? JB.JointState.ExtensionCm : JB.JointState.AngleDeg;
		JG.SyncedSpeed = bPiston ? JB.JointState.ExtensionSpeedCmS : JB.JointState.AngularSpeedDegS;
		JG.VisualPos = JG.SyncedPos;
		JG.Comp = JointGroupComps[g];
	}
	for (int32 i = 0; i < S.Blocks.Num(); ++i)
	{
		if (Graph.BlockGroup.IsValidIndex(i))
		{
			BlockJointGroup[i] = Graph.BlockGroup[i];
		}
		if (Graph.BlockJoint.IsValidIndex(i) && Graph.BlockJoint[i] > 0)
		{
			BlockJointOwnGroup[i] = Graph.BlockJoint[i];
		}
	}
	// 3) parent-before-child update order (by hierarchy depth)
	TArray<int32> Depth;
	Depth.SetNumZeroed(Graph.Groups.Num());
	JointGroupOrder.Reset();
	for (int32 g = 1; g < Graph.Groups.Num(); ++g)
	{
		int32 D = 0;
		int32 Cur = Graph.Groups[g].ParentGroup;
		int32 Guard = 0;
		while (Cur > 0 && Graph.Groups.IsValidIndex(Cur) && Guard++ < 64)
		{
			++D;
			Cur = Graph.Groups[Cur].ParentGroup;
		}
		Depth[g] = D;
		JointGroupOrder.Add(g);
	}
	JointGroupOrder.Sort([&Depth](int32 A, int32 B) { return Depth[A] != Depth[B] ? Depth[A] < Depth[B] : A < B; });
	JointGroupCount = Graph.Groups.Num() - 1;
}

FTransform AExoStructureActor::ComputeJointGroupLocal(int32 GroupIndex) const
{
	if (GroupIndex <= 0 || !JointGroups.IsValidIndex(GroupIndex))
	{
		return FTransform::Identity;
	}
	const FJointGroupVisual& JG = JointGroups[GroupIndex];
	// Same pure function as ExoJoints::GetGroupLocalTransform (shared with GetGroupDeltaTransform / seats):
	// rotor / hinge = rotation about the rest pivot and axis, piston = translation along the rest axis.
	return ExoJoints::ComputeGroupLocalTransform(JG.Kind, JG.PivotLocalCm, JG.AxisLocal, JG.VisualPos);
}

bool AExoStructureActor::RefreshJointSyncState(const FExoStructure& S)
{
	// Structures without joint groups: nothing to refresh unless the snapshot gained complete joints (then a rebuild is
	// needed to create the group components / group ISMs). Cheap check for the common joint-free structure.
	if (JointGroups.Num() <= 1)
	{
		return !ExoJoints::StructureHasCompleteJoint(S);
	}
	if (BlockJointGroup.Num() != S.Blocks.Num())
	{
		return false;
	}
	// Topology / rest axes must still match what the group components were built for (e.g. hinge Axis changed via
	// ExoJointSet does not change the visual hash but changes the rotation axis -> rebuild).
	ExoJoints::FExoJointGraph Fresh;
	ExoJoints::BuildGraph(S, Fresh);
	if (HashJointGraph(Fresh) != LastJointTopologyHash)
	{
		return false;
	}
	// Pose refresh (live QA fix): angle / extension / speeds arrive with every StructureSync (10 Hz while moving, 2 Hz
	// idle for functional structures). Without this the visual pose stayed frozen at the first build's snapshot.
	for (int32 g = 1; g < JointGroups.Num(); ++g)
	{
		FJointGroupVisual& JG = JointGroups[g];
		if (!S.Blocks.IsValidIndex(JG.JointBlock))
		{
			continue;
		}
		const FExoBlockInstance& JB = S.Blocks[JG.JointBlock];
		const bool bPiston = JG.Kind == ExoJoints::EExoJointKind::Piston;
		JG.SyncedPos = bPiston ? JB.JointState.ExtensionCm : JB.JointState.AngleDeg;
		JG.SyncedSpeed = bPiston ? JB.JointState.ExtensionSpeedCmS : JB.JointState.AngularSpeedDegS;
	}
	return true;
}

FTransform AExoStructureActor::GetJointGroupDelta(int32 GroupIndex) const
{
	FTransform Total = FTransform::Identity;
	int32 Cur = GroupIndex;
	int32 Guard = 0;
	while (Cur > 0 && JointGroups.IsValidIndex(Cur) && Guard++ < 64)
	{
		// UE FTransform (A * B) applies A first, then B: child local first, then parent groups.
		Total = Total * ComputeJointGroupLocal(Cur);
		Cur = JointGroups[Cur].ParentGroup;
	}
	return Total;
}

FTransform AExoStructureActor::GetJointBlockDelta(int32 BlockIndex) const
{
	if (!BlockJointGroup.IsValidIndex(BlockIndex) || BlockJointGroup[BlockIndex] <= 0)
	{
		return FTransform::Identity;
	}
	return GetJointGroupDelta(BlockJointGroup[BlockIndex]);
}

void AExoStructureActor::UpdateJointGroups(float Dt)
{
	if (JointGroups.Num() <= 1 || Dt <= 0.0f)
	{
		return;
	}
	for (const int32 g : JointGroupOrder)
	{
		FJointGroupVisual& JG = JointGroups[g];
		if (!JG.Comp)
		{
			continue;
		}
		// Extrapolate the last synced pose with the synced speed (smooth between 10 Hz joint syncs) and pull gently
		// toward the authoritative snapshot; snap on large errors (teleport / settings jump).
		JG.VisualPos += JG.SyncedSpeed * Dt;
		const float Pull = FMath::Clamp(Dt * 12.0f, 0.0f, 1.0f);
		if (JG.Kind == ExoJoints::EExoJointKind::Piston)
		{
			const float Delta = JG.SyncedPos - JG.VisualPos;
			JG.VisualPos = (FMath::Abs(Delta) > 150.0f) ? JG.SyncedPos : (JG.VisualPos + Delta * Pull);
			JG.VisualPos = FMath::Clamp(JG.VisualPos, 0.0f, ExoJoints::MaxMaxExtensionCm);
		}
		else
		{
			const float Delta = FMath::UnwindDegrees(JG.SyncedPos - JG.VisualPos);
			const float SnapDeg = (JG.Kind == ExoJoints::EExoJointKind::Hinge) ? 45.0f : 120.0f;
			JG.VisualPos = (FMath::Abs(Delta) > SnapDeg) ? JG.SyncedPos : (JG.VisualPos + Delta * Pull);
			if (JG.Kind == ExoJoints::EExoJointKind::Hinge)
			{
				JG.VisualPos = FMath::Clamp(JG.VisualPos, ExoJoints::MinHingeAngleDeg, ExoJoints::MaxHingeAngleDeg);
			}
			else
			{
				JG.VisualPos = FMath::UnwindDegrees(JG.VisualPos);
			}
		}
		JG.Comp->SetRelativeTransform(ComputeJointGroupLocal(g));
		// Piston rod: pivot at the rod base on the +X face; the group component translates it with the extension and the
		// instance scale stretches the 100 cm rod mesh to the current extraction length.
		if (JG.Kind == ExoJoints::EExoJointKind::Piston && JG.RodIndex != INDEX_NONE)
		{
			if (UInstancedStaticMeshComponent* RodIsm = JG.RodIsm.Get())
			{
				if (JG.RodIndex >= 0 && JG.RodIndex < RodIsm->GetInstanceCount())
				{
					FTransform Xf = JG.RodBaseXf;
					const float Len = FMath::Max(JG.VisualPos, 1.0f);
					Xf.SetScale3D(FVector(JG.RodScale * Len / ExoJoints::PistonRodUnitLengthCm, JG.RodScale, JG.RodScale));
					RodIsm->UpdateInstanceTransform(JG.RodIndex, Xf, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ false);
				}
			}
		}
	}
}

void AExoStructureActor::SyncFromStructure(const FExoStructure& S)
{
	ExoBlocks::EnsureInit();
	StructureId = S.Id;
	const FQuat StructureRot = S.Rotation.GetNormalized();

	// Stage 5.4: always refresh the motion target from the snapshot (dynamic structures move between StructureSyncs; the
	// actor interpolates toward it in Tick instead of snapping). The first sync / a far teleport snaps.
	if (!bHasSyncedOnce || !bHasMotionTarget)
	{
		SnapActorToTransform(S.OriginCm, StructureRot);
	}
	else
	{
		SetMotionTarget(S.OriginCm, StructureRot);
	}

	// Stage 5.2: cached rotor target speeds refresh on EVERY sync (OutPowerW changes at 2 Hz while the visual hash stays equal).
	RotorTargetSpeedByBlock.Reset();
	for (int32 i = 0; i < S.Blocks.Num(); ++i)
	{
		const FExoBlockInstance& Block = S.Blocks[i];
		const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
		if (Def && !Def->RotorMeshPath.IsEmpty() && Def->RotorMaxRadPerSec > 0.0f)
		{
			RotorTargetSpeedByBlock.Add(i, ComputeRotorTargetSpeedRad(*Def, Block));
		}
	}

	// 2 Hz functional StructureSyncs mostly change only power/machine state: skip the ISM rebuild when visuals are identical.
	const uint32 VisualHash = ComputeVisualHash(S);
	if (bHasSyncedOnce && VisualHash == LastVisualHash)
	{
		// Stage 6.0 mechanisms: joint pose (angle / extension / speeds) and joint Axis do not change the visual hash but
		// DO change the rendered pose -> refresh the per-group sync baselines on every snapshot; a changed joint topology /
		// axis makes RefreshJointSyncState return false and falls through to the full rebuild below.
		if (RefreshJointSyncState(S))
		{
			// Stage 5.6: telemetry / vehicle settings (ride height) may change while the block layout stays identical.
			ApplyVehicleRuntime(S);
			return;
		}
	}

	// Stage 6.0 mechanisms: drop the previous joint group components + group-local ISMs before the shared ISM clear
	// (group ISMs are owned by the group components and rebuilt below from the fresh topology).
	ResetJointGroups();

	// Stage 5.4: the actor transform follows the motion target (SnapActorToTransform / SetMotionTarget above); ISM
	// instances live in actor-local space, so rebuilding them here stays correct while the actor is interpolating.
	for (UInstancedStaticMeshComponent* Ism : OwnedIsms)
	{
		if (IsValid(Ism))
		{
			Ism->ClearInstances();
			Ism->SetVisibility(false);
		}
	}
	TotalInstances = 0;
	CachedWorldBounds = FBox(ForceInit);
	Rotors.Reset();
	ResetVehicleDynamicParts();
	ResetDoorLeaves();
	VerifyVehicleSpinConventionOnce();
	// Stage 6.0 mechanisms: joint topology (lighter side moves, nested groups) -> nested scene components; blocks in
	// non-root groups are rendered into group-local ISMs attached to their group component (smooth per-frame transforms).
	BuildJointGroups(S);

	TMap<UInstancedStaticMeshComponent*, TArray<FTransform>> Batches;
	const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
	FBox WorldBounds(ForceInit);
	int32 MissingDynamicMeshes = 0;
	bool bSawVehicleBlock = false;

	// ---- Stage 6.0 wall merge: contiguous complete mergeable blocks in one lattice line -> one scaled run instance
	// (flush per-cell mesh + seamless triplanar material). Merge classes whose assets are missing fall back to the
	// legacy per-block mesh path so nothing ever disappears when content is not imported.
	TArray<ExoBlockMerge::FRun> MergeRuns;
	TArray<uint8> MergeHandled;
	ExoBlockMerge::ComputeRuns(S, MergeRuns, MergeHandled);
	// Stage 6.0 mechanisms: merged wall runs must never span across a moving joint group. Runs that touch any block in a
	// non-root joint group are dropped; their blocks fall back to the legacy per-block path inside their group ISMs
	// (static root runs keep merging as before; no duplicates, no missing blocks).
	if (JointGroupCount > 0)
	{
		MergeRuns.RemoveAll([this, &MergeHandled](const ExoBlockMerge::FRun& Run)
		{
			for (const int32 B : Run.BlockIndices)
			{
				if (BlockJointGroup.IsValidIndex(B) && BlockJointGroup[B] > 0)
				{
					for (const int32 RB : Run.BlockIndices)
					{
						if (MergeHandled.IsValidIndex(RB))
						{
							MergeHandled[RB] = 0;
						}
					}
					return true;
				}
			}
			return false;
		});
	}
	const int32 NumMergeClasses = static_cast<int32>(ExoBlockMerge::EMergeClass::Num);
	TArray<uint8> MergeClassAvail;
	MergeClassAvail.SetNumZeroed(NumMergeClasses);
	for (int32 C = 1; C < NumMergeClasses; ++C)
	{
		const ExoBlockMerge::EMergeClass Cls = static_cast<ExoBlockMerge::EMergeClass>(C);
		const FString MeshPath = ExoBlockMerge::MeshPathForClass(Cls);
		const FString MatPath = ExoBlockMerge::MaterialPathForClass(Cls);
		MergeClassAvail[C] = (!MeshPath.IsEmpty() && GetMesh(MeshPath) != nullptr && !MatPath.IsEmpty() && GetMaterial(MatPath) != nullptr) ? 1 : 0;
	}
	MergedInstances = 0;

	for (int32 BlockIdx = 0; BlockIdx < S.Blocks.Num(); ++BlockIdx)
	{
		const FExoBlockInstance& Block = S.Blocks[BlockIdx];
		const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
		if (!Def)
		{
			continue; // unknown def id: skip defensively (persistence may hold stale ids)
		}
		const FIntVector Size = SafeSize(ExoBlocks::SizeCellsFor(*Def, S.GridKind));
		const FVector CellLocalCm(
			static_cast<double>(Block.Cell.X) * CellCm,
			static_cast<double>(Block.Cell.Y) * CellCm,
			static_cast<double>(Block.Cell.Z) * CellCm);

		const bool bFrame = Block.Progress == 0;
		const bool bComplete = Block.Progress >= 100;
		// Stage 6.0 mechanisms: blocks in a non-root joint group are rendered into group-local ISMs attached to the
		// group's nested scene component (driven every frame by UpdateJointGroups); root blocks keep the legacy path.
		const int32 JointGroupIdx = (JointGroupCount > 0 && BlockJointGroup.IsValidIndex(BlockIdx)) ? BlockJointGroup[BlockIdx] : 0;
		const bool bMovingBlock = JointGroupIdx > 0;

		// Stage 6.0: complete mergeable blocks are rendered by the merged-run pass (one scaled instance per run,
		// including length-1 runs) -> skip them in the per-block loop. Frame/partial stages keep the legacy meshes.
		const bool bMergeHandled = bComplete && MergeHandled.IsValidIndex(BlockIdx) && MergeHandled[BlockIdx] != 0;
		if (bMergeHandled)
		{
			const ExoBlockMerge::EMergeClass Cls = ExoBlockMerge::ClassForDef(*Def);
			const int32 ClsIdx = static_cast<int32>(Cls);
			if (ClsIdx > 0 && ClsIdx < NumMergeClasses && MergeClassAvail[ClsIdx] != 0)
			{
				continue;
			}
		}

		const bool bWheelFamily = Def->Family == EExoBlockFamily::Wheel;
		const bool bTrackFamily = Def->Family == EExoBlockFamily::Track;
		// Stage 5.9.4: complete tracks draw their housing / frame mesh as a DYNAMIC instance inside BuildTrackInstance so the
		// whole assembly (frame + pads + rollers + sprocket + idler) follows the RideHeight setting; only when the frame mesh
		// asset is missing fall back to the static preview/fallback instance here.
		// Stage 6.0 mechanisms: wheels / tracks inside a moving joint group keep their complete mount / housing mesh as a
		// static group instance (they follow the joint motion; per-wheel spin/steer IK stays on root-group vehicles).
		const bool bDynamicTrackFrame = bComplete && bTrackFamily && !bMovingBlock && !Def->VehicleMountMeshPath.IsEmpty() && GetMesh(Def->VehicleMountMeshPath) != nullptr;
		if (!bDynamicTrackFrame)
		{
		// ---- mesh (complete mesh for all stages; complete wheel/track blocks use their static mount/housing mesh instead:
		// the full assembly in MeshCompletePath is only a preview mesh) + fallback cube when the asset is missing
		FString UseMeshPath = Def->MeshCompletePath;
		if (bComplete && (bWheelFamily || bTrackFamily) && !Def->VehicleMountMeshPath.IsEmpty())
		{
			UseMeshPath = Def->VehicleMountMeshPath;
		}
		bool bUsingFallback = false;
		if (UseMeshPath.IsEmpty() || !GetMesh(UseMeshPath))
		{
			UseMeshPath = ExoConVisuals::DefaultMeshAssetPath;
			bUsingFallback = true;
		}

		// ---- stage material override (empty = keep the mesh's own PBR materials)
		FString UseMaterialPath;
		if (bFrame)
		{
			UseMaterialPath = Def->FrameMaterialPath.IsEmpty() ? FString(ExoConVisuals::FrameMaterialAssetPath) : Def->FrameMaterialPath;
			if (bUsingFallback && !ExoConVisuals::LoadMaterialAsset(UseMaterialPath))
			{
				UseMaterialPath = ExoConVisuals::DefaultMaterialAssetPath;
			}
		}
		else if (!bComplete)
		{
			UseMaterialPath = Def->PartialMaterialPath.IsEmpty() ? FString(ExoConVisuals::PartialMaterialAssetPath) : Def->PartialMaterialPath;
			if (bUsingFallback && !ExoConVisuals::LoadMaterialAsset(UseMaterialPath))
			{
				UseMaterialPath = ExoConVisuals::DefaultMaterialAssetPath;
			}
		}
		else if (bUsingFallback)
		{
			UseMaterialPath = ExoConVisuals::DefaultMaterialAssetPath;
		}

		// Stage 5.8 glass: complete glass blocks keep the mesh's own translucent materials (M_Con_Glass on slot "Glass",
		// MI_Con_MetalDark on the frame) and never cast shadows (light passes through; collision stays solid).
		// Stage 6.0: the framed Window uses the same own-material + no-shadow treatment; Door/GarageDoor frames are
		// visual only (no ISM collision: the animated leaf carries the collision while closed so the doorway is passable
		// when open).
		const bool bGlassComplete = bComplete && (Def->Family == EExoBlockFamily::Glass || Def->Family == EExoBlockFamily::Window);
		const bool bDoorComplete = bComplete && IsDoorFamily(Def->Family);
		UInstancedStaticMeshComponent* Ism = bMovingBlock
			? GetOrCreateJointGroupIsm(JointGroupIdx, UseMeshPath, UseMaterialPath, /*bCollision*/ !bFrame && !bDoorComplete, bFrame, /*bNoShadow*/ bGlassComplete)
			: GetOrCreateIsm(UseMeshPath, UseMaterialPath, /*bCollision*/ !bFrame && !bDoorComplete, bFrame, /*bNoShadow*/ bGlassComplete);
		if (!Ism)
		{
			continue;
		}

		FTransform LocalXf;
		if (bUsingFallback)
		{
			// Unit cube (pivot at centre): cover the exact occupied cell box, ignore LocalRot.
			const FVector Scale(Size.X * CellCm / 100.0, Size.Y * CellCm / 100.0, Size.Z * CellCm / 100.0);
			const FVector Center = CellLocalCm + FVector(Size.X, Size.Y, Size.Z) * (CellCm * 0.5);
			LocalXf = FTransform(FQuat::Identity, Center, Scale);
		}
		else
		{
			// Authored mesh: min corner at cell corner; construction pieces scaled to the grid cell, functional scale 1.
			const float Scale = MeshScaleForBlock(*Def, S.GridKind);
			if (Def->Family == EExoBlockFamily::Wheel || Def->Family == EExoBlockFamily::Track)
			{
				// Stage 5.6 hotfix #2: vehicle mount / housing meshes are yawed about the cell footprint centre
				// (matches the build ghost and the dynamic wheel / track parts below), never about the min corner.
				const FQuat Yaw = ExoGrid::VehicleYawQuat(ExoGrid::YawStepsFromQuat(Block.LocalRot));
				const FVector SizeLocalCm(Size.X * CellCm, Size.Y * CellCm, Size.Z * CellCm);
				LocalXf = ExoGrid::PivotAboutCentre(CellLocalCm, SizeLocalCm, Yaw);
				LocalXf.SetScale3D(FVector(Scale));
			}
			else
			{
				LocalXf = FTransform(Block.LocalRot.GetNormalized(), CellLocalCm, FVector(Scale));
			}
		}

		Batches.FindOrAdd(Ism).Add(LocalXf);
		} // if (!bDynamicTrackFrame)
		WorldBounds += ExoStructureOps::BlockWorldBounds(S, Block, Def);

		// ---- Stage 5.2: wind turbine rotor (complete blocks with a rotor mesh): one instance per spinning rotor.
		// Stage 5.8 POWER-GEN: rotor mesh also applies to the hydro generator's runner (same data-driven Rotor* fields).
		if (bComplete && (Def->Family == EExoBlockFamily::WindTurbine || Def->Family == EExoBlockFamily::HydroTurbine) && !Def->RotorMeshPath.IsEmpty() && Def->RotorMaxRadPerSec > 0.0f)
		{
			// Skip the rotor when its mesh asset is missing (never spawn a placeholder cube spinning in the hub).
			if (GetMesh(Def->RotorMeshPath))
			{
				UInstancedStaticMeshComponent* RotorIsm = GetOrCreateIsm(Def->RotorMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ true);
				if (RotorIsm)
				{
					const float Scale = MeshScaleForBlock(*Def, S.GridKind);
					FExoRotorInstance Rotor;
					Rotor.BlockIndex = BlockIdx;
					Rotor.Ism = RotorIsm;
					Rotor.Axis = Def->RotorAxis.GetSafeNormal();
					if (Rotor.Axis.IsNearlyZero())
					{
						Rotor.Axis = FVector(1.0, 0.0, 0.0);
					}
					// Hub pose in actor space (translation = Cell + blockRot * (scale * RotorOffsetCm), rotation = blockRot).
					Rotor.BaseXf = ComputeRotorBaseTransform(*Def, Block, CellLocalCm, Scale);
					const float Angle = RotorAngleByBlock.FindRef(BlockIdx);
					const FTransform InitXf = ComputeRotorInstanceTransform(Rotor.BaseXf, Rotor.Axis, Angle);
					Rotor.InstanceIndex = RotorIsm->AddInstance(InitXf, /*bWorldSpace*/ false);
					RotorIsm->SetVisibility(true);
					Rotors.Add(Rotor);
				}
			}
		}

		// ---- Stage 5.6: animated vehicle parts for complete wheel / track blocks (dynamic ISMs, never fallback cubes).
		// Frame (Progress 0) and partial (1..99) stages keep the old preview behaviour (MeshCompletePath ISM above).
		if (bComplete && bWheelFamily && !bMovingBlock)
		{
			bSawVehicleBlock = true;
			BuildWheelInstance(BlockIdx, Block, *Def, CellLocalCm, MissingDynamicMeshes);
		}
		else if (bComplete && bTrackFamily && !bMovingBlock)
		{
			bSawVehicleBlock = true;
			BuildTrackInstance(BlockIdx, Block, *Def, CellLocalCm, MissingDynamicMeshes);
		}

		// ---- Stage 6.0: dynamic leaf for complete doors / garage doors (pivot conventions in ComputeDoorLeafTransform).
		// Doors on moving joint groups render as static group instances (their complete mesh above) and follow the group.
		if (bComplete && IsDoorFamily(Def->Family) && !bMovingBlock)
		{
			BuildDoorLeaf(BlockIdx, Block, *Def, CellLocalCm, MeshScaleForBlock(*Def, S.GridKind));
		}

		// ---- Stage 6.0 mechanisms: moving head (rotor / hinge) or piston rod drawn inside the joint's own group component.
		// The group transform supplies the rotation about the block-centre pivot / the translation along +X, so the head
		// instance only carries its rest hub pose (Def.RotorMeshPath + Def.RotorOffsetCm); the piston rod instance is
		// stretched along local +X by the extension in UpdateJointGroups. Base / housing meshes are rendered above in the
		// joint block's own group (MeshCompletePath; mechanism families are never merge candidates).
		if (bComplete && JointGroupCount > 0 && ExoJoints::IsJointFamily(Def->Family) && !Def->RotorMeshPath.IsEmpty()
			&& BlockJointOwnGroup.IsValidIndex(BlockIdx) && BlockJointOwnGroup[BlockIdx] > 0 && JointGroups.IsValidIndex(BlockJointOwnGroup[BlockIdx]))
		{
			const int32 HeadGroup = BlockJointOwnGroup[BlockIdx];
			UInstancedStaticMeshComponent* HeadIsm = GetOrCreateJointGroupIsm(HeadGroup, Def->RotorMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ true, /*bNoShadow*/ false);
			if (HeadIsm)
			{
				const float Scale = MeshScaleForBlock(*Def, S.GridKind);
				const FTransform HubXf = ComputeRotorBaseTransform(*Def, Block, CellLocalCm, Scale);
				const ExoJoints::EExoJointKind JKind = ExoJoints::KindForFamily(Def->Family);
				if (JKind == ExoJoints::EExoJointKind::Piston)
				{
					FJointGroupVisual& JG = JointGroups[HeadGroup];
					const float Len = FMath::Max(Block.JointState.ExtensionCm, 1.0f);
					FTransform RodXf = HubXf;
					RodXf.SetScale3D(FVector(Scale * Len / ExoJoints::PistonRodUnitLengthCm, Scale, Scale));
					JG.RodBaseXf = HubXf;
					JG.RodScale = Scale;
					JG.RodIsm = HeadIsm;
					JG.RodIndex = HeadIsm->AddInstance(RodXf, /*bWorldSpace*/ false);
					HeadIsm->SetVisibility(true);
				}
				else
				{
					HeadIsm->AddInstance(HubXf, /*bWorldSpace*/ false);
					HeadIsm->SetVisibility(true);
				}
				++JointHeadInstances;
				++TotalInstances;
			}
		}
	}

	// ---- Stage 6.0 merged wall/floor/plate runs: ONE scaled instance per run (flush per-cell mesh -> flush seams,
	// seamless triplanar material in actor-local space -> no texture seams, no stretched UVs). ISM box collision scales
	// with the instance transform, so the run keeps a solid collider covering every merged cell.
	for (const ExoBlockMerge::FRun& MRun : MergeRuns)
	{
		const int32 ClsIdx = static_cast<int32>(MRun.Class);
		if (ClsIdx <= 0 || ClsIdx >= NumMergeClasses || MergeClassAvail[ClsIdx] == 0 || MRun.Size.X < 1 || MRun.Size.Y < 1 || MRun.Size.Z < 1)
		{
			continue;
		}
		const FString MeshPath = ExoBlockMerge::MeshPathForClass(MRun.Class);
		const FString MatPath = ExoBlockMerge::MaterialPathForClass(MRun.Class);
		UInstancedStaticMeshComponent* RunIsm = GetOrCreateIsm(MeshPath, MatPath, /*bCollision*/ true, /*bFrameStyle*/ false, /*bNoShadow*/ false);
		if (!RunIsm)
		{
			continue;
		}
		const double Unit = CellCm / 100.0;
		const FVector RunPos(static_cast<double>(MRun.Start.X) * CellCm, static_cast<double>(MRun.Start.Y) * CellCm, static_cast<double>(MRun.Start.Z) * CellCm);
		const FVector RunScale(static_cast<double>(MRun.Size.X) * Unit, static_cast<double>(MRun.Size.Y) * Unit, static_cast<double>(MRun.Size.Z) * Unit);
		Batches.FindOrAdd(RunIsm).Add(FTransform(FQuat::Identity, RunPos, RunScale));
		// World AABB of the run (same convention as BlockWorldBounds: transform the block-local box by the structure pose).
		const FBox RunLocal(FVector(MRun.Start.X, MRun.Start.Y, MRun.Start.Z) * CellCm, FVector(MRun.Start.X + MRun.Size.X, MRun.Start.Y + MRun.Size.Y, MRun.Start.Z + MRun.Size.Z) * CellCm);
		WorldBounds += RunLocal.TransformBy(FTransform(S.Rotation, S.OriginCm));
		++MergedInstances;
	}

	for (TPair<UInstancedStaticMeshComponent*, TArray<FTransform>>& Pair : Batches)
	{
		UInstancedStaticMeshComponent* Ism = Pair.Key;
		if (!IsValid(Ism) || Pair.Value.Num() == 0)
		{
			continue;
		}
		Ism->AddInstances(Pair.Value, false, false);
		Ism->SetVisibility(true);
		TotalInstances += Pair.Value.Num();
	}

	// Drop cached spin state of blocks that no longer carry a rotor.
	{
		TArray<int32> StaleKeys;
		for (const TPair<int32, float>& Pair : RotorAngleByBlock)
		{
			if (!RotorTargetSpeedByBlock.Contains(Pair.Key))
			{
				StaleKeys.Add(Pair.Key);
			}
		}
		for (const int32 Key : StaleKeys)
		{
			RotorAngleByBlock.Remove(Key);
			RotorCurrentSpeedByBlock.Remove(Key);
		}
	}
	// Tick while rotors spin, vehicle parts animate and/or the actor is still interpolating toward its motion target.
	SetActorTickEnabled(HasAnimatedParts() || bMotionActive);

	CachedWorldBounds = WorldBounds.IsValid ? WorldBounds : FBox(S.OriginCm, S.OriginCm);
	LastVisualHash = VisualHash;
	bHasSyncedOnce = true;

	if (bSawVehicleBlock)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoVehActor: structure %d vehicle parts: wheels=%d tracks=%d pads=%d rollers=%d sprockets=%d; total instances=%d, missing meshes=%d"),
			StructureId, Wheels.Num(), Tracks.Num(), VehicleDynPads, VehicleDynRollers, VehicleDynSprockets, GetVehicleDynamicInstanceCount(), MissingDynamicMeshes);
	}

	// Stage 5.6: pose the freshly built wheel / track instances from the telemetry carried in this snapshot (and enable ticking).
	ApplyVehicleRuntime(S);
}
