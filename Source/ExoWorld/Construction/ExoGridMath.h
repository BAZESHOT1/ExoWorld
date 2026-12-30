// ExoWorld Stage 5 — building grid math (local coordinate system, alignment, rotation, snapping).
// Implemented by Agent GRID in Construction/ExoGridMath.cpp. Pure functions -> testable headless.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoGrid
{
	/** Cell edge length in cm for a grid kind (0 = Big 1 m = 100 cm, 1 = Small 0.25 m = 25 cm). */
	constexpr float CellCm(int32 GridKind) { return GridKind == 0 ? 100.0f : 25.0f; }

	/**
	 * Builds the local basis of a new structure from a surface hit:
	 *  - contact point (world cm), surface normal; local +Z = up axis, local +X = forward (yaw of player), local +Y = right.
	 *  - Surface mode: +Z = surface normal (clamped so slopes steeper than ~50° fall back to horizontal blend),
	 *    +X = player forward projected onto the contact plane.
	 *  - World mode: identity axes (world horizontal), origin = contact snapped to grid step.
	 *  - Free mode: contact point + yaw/pitch/roll given by the player.
	 *  - Result origin is snapped to CellCm(GridKind) grid along the local axes.
	 */
	struct FBasis
	{
		FVector OriginCm = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
	};
	EXOWORLD_API FBasis ComputeFirstBasis(const FVector& ContactCm, const FVector& Normal, const FQuat& ViewRotation, EExoBuildAlign Align, int32 GridKind);

	/** Applies yaw/pitch/roll steps (degrees, multiples of 45 or arbitrary for fine tuning) to a preview rotation. */
	EXOWORLD_API FQuat AddLocalRotation(const FQuat& Base, float YawDeg, float PitchDeg, float RollDeg);

	/**
	 * Given a structure, an aim hit (world point + normal + aimed block/cell), preview footprint size (cells) and local rotation,
	 * computes the snapped preview min-corner cell. Modes: face-adjacent placement (primary), corner/edge alignment, center, free local plane.
	 * Returns true when a snapped candidate exists.
	 */
	EXOWORLD_API bool SnapPreviewToStructure(const FExoStructure& S, const FVector& AimPointCm, const FVector& AimNormalCm, const FIntVector& SizeCells,
		const FQuat& LocalRot, bool bHorizontalSnap, FIntVector& OutCell, int32& OutSnapKind);

	/** Computes the frame transform (world) of a preview block from structure + cell + local rot. */
	EXOWORLD_API FTransform PreviewWorldTransform(const FExoStructure& S, const FIntVector& Cell, const FQuat& LocalRot, const FIntVector& SizeCells, int32 GridKind);

	// ============================================================================================ Stage 5.4 (Agent BUILDSNAP)
	// ---- build projection distance (Ctrl + mouse wheel in build mode)
	constexpr float MinProjectionDistanceCm = 150.0f;
	constexpr float MaxProjectionDistanceCm = 3000.0f;
	constexpr float DefaultProjectionDistanceCm = 600.0f;
	constexpr float ProjectionWheelStepCm = 50.0f;
	/** View pitch (degrees, negative = looking down) at or below which a ground hit within the projection distance is placed on the surface. */
	constexpr float GroundAimPitchDeg = -10.0f;
	/** Magnetic assist: a ray that passes this close (cm) to a structure block cell box still snaps to that block's face. */
	constexpr float MagneticToleranceCm = 30.0f;
	/** A hit within this distance (cm) of the top/bottom cap of the aimed block prefers stacking on that cap when looking down/up. */
	constexpr float CapFacePreferenceCm = 14.0f;

	/** Result of the magnetic block pick: ray vs structure block cell boxes, with a tolerance for near misses. */
	struct FMagneticBlockPick
	{
		int32 StructureId = 0;
		int32 BlockIndex = INDEX_NONE;
		FVector HitCm = FVector::ZeroVector;          // world cm: ray entry point (hit) or closest point on the block box (near miss)
		FVector NormalCm = FVector::UpVector;         // world outward face normal of the picked face
		FVector LocalHitCm = FVector::ZeroVector;     // HitCm in the picked structure's local lattice space
		FVector LocalNormal = FVector::UpVector;      // outward face normal in structure-local axes
		FVector LocalRayDir = FVector::ForwardVector; // aim direction in structure-local axes (unit)
		double RayDistCm = 0.0;                       // distance along the ray to the hit / closest approach
		double MissCm = 0.0;                          // 0 = the ray intersects the block cell box; > 0 = near-miss distance
		bool bHit = false;
	};

	/**
	 * Stage 5.4 magnetic block pick: scans every structure's block cell boxes (any rotation, Big/Small grid, multi-cell
	 * footprints). A ray that intersects a box picks the nearest entry point (bHit = true, normal = entry face). When the
	 * ray hits nothing, the box whose closest approach to the ray is within ToleranceCm is picked (bHit = false, normal =
	 * box face nearest to the closest point). Hits always win over misses; misses rank by MissCm then RayDistCm.
	 */
	EXOWORLD_API bool FindMagneticBlockPick(const TMap<int32, TSharedPtr<FExoStructure>>& Structures, const FVector& RayOriginCm, const FVector& RayDirCm,
		double MaxDistCm, double ToleranceCm, FMagneticBlockPick& OutPick);

	/**
	 * Preview footprint (lattice cells) after a local preview rotation (R/T/Y): rotations within ~7 deg of a multiple of
	 * 90 deg use the rotated extents (2x1 -> 1x2 for a 90 deg yaw); arbitrary tilts keep the unrotated footprint
	 * (the server validates occupancy with the unrotated footprint).
	 */
	EXOWORLD_API FIntVector RotatedFootprintSize(const FIntVector& BaseSize, const FQuat& LocalRot);

	/**
	 * Stage 5.4 magnetic face snap: picks the cell adjacent to the aimed block on the face that best matches the aim
	 * (hit normal + ray direction). All 6 faces are supported in structure-local axes: top (+Z), bottom (-Z) and the
	 * four side faces (±X, ±Y), so rotated lattices (e.g. 45 deg yaw) and Big/Small grids work identically.
	 *  - The minimum corner on the face axis is placed flush against the aimed block's cell box.
	 *  - Tangential axes: FaceAligned = min-aligned to the aimed block when the preview is >= the aimed block's size on
	 *    that axis, otherwise aligned to the aimed cell under the hit point (1x1 ghost on a 2x1 machine lands on the aimed
	 *    half). Center / Edge / Corner follow the SnapMode enum.
	 *  - Cap preference: when the hit lands within CapFacePreferenceCm of the top face while looking down (or the bottom
	 *    face while looking up), that cap face is chosen when its adjacent candidate is free.
	 *  - bHorizontalSnap (V): only the top (+Z) face is considered.
	 *  - SnapMode: 0 AutoFace (FaceAligned -> Center -> Edge -> Corner on the chosen face, first free wins; the FaceAligned
	 *    cell is returned when all overlap so the caller reports "Occupied"), 1 Face, 2 Edge, 3 Corner, 4 Center.
	 * Returns false only when AimedBlockIndex is invalid (Free mode / fallback is handled by the legacy snap).
	 */
	EXOWORLD_API bool SnapMagneticFace(const FExoStructure& S, int32 AimedBlockIndex, const FMagneticBlockPick& Pick, const FIntVector& SizeCells,
		bool bHorizontalSnap, int32 SnapMode, FIntVector& OutCell, int32& OutSnapKind, int32& OutFaceAxis, int32& OutFaceSign);

	/** Projection distance step: clamps to [MinProjectionDistanceCm, MaxProjectionDistanceCm]. WheelDelta is in notches (+ = farther);
	 *  raw 120-based wheel deltas (|Delta| >= 60, e.g. 120 per notch) are normalised to notches. */
	EXOWORLD_API float AdjustProjectionDistanceCm(float CurrentCm, float WheelDelta);

	/**
	 * Surface vs air projection decision for a new structure: surface placement only when the player explicitly aims down
	 * toward the ground (ViewPitchDeg <= GroundAimPitchDeg) AND the ground hit lies within ProjectionDistanceCm. Otherwise
	 * the block is projected in the air along the view ray at ProjectionDistanceCm.
	 */
	EXOWORLD_API bool ShouldUseAirProjection(float ViewPitchDeg, double GroundDistCm, float ProjectionDistanceCm, bool bHasGroundHit);

	/** Air projection target point = ViewOriginCm + ViewDirCm * clamp(ProjectionDistanceCm). */
	EXOWORLD_API FVector AirProjectionTarget(const FVector& ViewOriginCm, const FVector& ViewDirCm, float ProjectionDistanceCm);

	/** Snaps a world point into the cell lattice of Basis (floor per local axis, CellCm(GridKind) step) -> cell min corner. */
	EXOWORLD_API FVector SnapPointToLattice(const FVector& WorldPointCm, const FBasis& Basis, int32 GridKind);

	// ============================================================================================ Stage 5.6 hotfix (BUILD-ROT)
	// Rotation-in-place: the mesh pivot of every placed block is the CELL MIN CORNER (CellToWorldCm(Cell)),
	// the visual centre is CellToWorldCm(Cell) + S.Rotation * LocalRot * (SizeLocalCm * 0.5).
	// Changing LocalRot must keep that visual centre (the anchor) fixed and only re-derive the cell/origin.

	/** Visual centre (world cm) of a block with local dimensions SizeLocalCm at Cell/LocalRot inside structure S. */
	EXOWORLD_API FVector BlockVisualCentreWorld(const FExoStructure& S, const FIntVector& Cell, const FQuat& LocalRot, const FVector& SizeLocalCm);

	/**
	 * Cell for the SAME visual centre after changing the local rotation to NewLocalRot:
	 *   Cell' = round((Unrotate(CentreWorldCm - S.OriginCm) - NewLocalRot * (SizeLocalCm * 0.5)) / CellCm) per axis.
	 * The centre error of the returned cell is <= half a cell per structure axis (zero for 1x1x1 cubes and for footprints
	 * whose half extents map onto the lattice, e.g. 3x3 yaw 90).
	 */
	EXOWORLD_API FIntVector CentrePreservingCell(const FExoStructure& S, const FVector& CentreWorldCm, const FQuat& NewLocalRot, const FVector& SizeLocalCm);

	/** Convenience overload: takes the old cell/orientation, returns the new cell for NewLocalRot (SizeCells = base footprint in cells). */
	EXOWORLD_API FIntVector CentrePreservingCell(const FExoStructure& S, const FIntVector& OldCell, const FQuat& OldLocalRot, const FQuat& NewLocalRot, const FIntVector& SizeCells);

	/**
	 * Same as CentrePreservingCell, but when the rounded cell is occupied by S it searches the 26 neighbouring cells
	 * (offset -1..1 per axis) and returns the FREE cell with the smallest centre error; returns the rounded cell when
	 * no neighbour is free (the caller reports "Occupied"). FootprintCells is the occupancy footprint tested with IsCellFree.
	 */
	EXOWORLD_API FIntVector CentrePreservingFreeCell(const FExoStructure& S, const FVector& CentreWorldCm, const FQuat& NewLocalRot, const FVector& SizeLocalCm, const FIntVector& FootprintCells);

	/**
	 * Origin of a new (first-block) structure so that the block's visual centre sits at CentreWorldCm with rotation Rotation:
	 *   origin = CentreWorldCm - Rotation * (SizeLocalCm * 0.5)
	 * When CellCm > 0 the origin is rounded to the nearest lattice point (multiples of CellCm along the LatticeRotation axes),
	 * so rotating the preview pivots around the block centre (never the min corner) while the origin stays on the lattice.
	 * Centre error <= half a cell per lattice axis (zero for a 1x1x1 cube and for 90 deg yaw of a 3x3 block; rotation = Identity
	 * returns the exact unrotated origin for a centre on the lattice).
	 */
	EXOWORLD_API FVector FirstBlockOriginForCentre(const FVector& CentreWorldCm, const FQuat& Rotation, const FVector& SizeLocalCm, double CellCm, const FQuat& LatticeRotation = FQuat::Identity);

	/**
	 * Stage 5.6 hotfix (vehicles): target cell for a wheel/track mounted UNDER an aimed structure block.
	 * Centred in X/Y under the aimed block footprint (aimed centre = AimedBlockCell + (AimedBlockSize - 1) / 2, integer),
	 * top face flush with the aimed block's bottom face: OutCell.Z = AimedBlockCell.Z - VehicleSizeCells.Z, so the cell
	 * directly above the vehicle footprint at Z = AimedBlockCell.Z is the aimed block itself (server mounting rule).
	 * Returns false for non-positive sizes.
	 */
	EXOWORLD_API bool VehicleMountCell(const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleSizeCells, FIntVector& OutCell);

	/**
	 * Stage 5.8 (side mounting): target cell for a wheel/track attached to a horizontal SIDE face of the aimed structure block.
	 * FaceAxis: 0 = +/-X face, 1 = +/-Y face; FaceSign: +1 / -1 (which side of the aimed block, in structure-local axes).
	 * The vehicle footprint sits in the free adjacent cells beside that face:
	 *   - flush against the face plane: along FaceAxis OutCell = AimedMin + AimedSize (positive face) or AimedMin - VehSize (negative face),
	 *     i.e. the vehicle's inner side face coincides with the aimed block's side face;
	 *   - centred along the other horizontal axis: OutCell = AimedMin + floor((AimedSize - VehSize) / 2) (cell alignment);
	 *   - top-aligned with the aimed block: OutCell.Z = AimedBlockCell.Z + AimedBlockSize.Z - VehicleSizeCells.Z, so a 1-cell-high
	 *     track sits at the aimed block's Z level and a 3x3 / 5x5 wheel hangs 2 / 4 cells below the hull bottom.
	 * Yaw-independent (uses the unrotated base footprint, like VehicleMountCell). Returns false for non-positive sizes or bad axis/sign.
	 */
	EXOWORLD_API bool VehicleSideMountCell(const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleSizeCells, int32 FaceAxis, int32 FaceSign, FIntVector& OutCell);

	/**
	 * Stage 5.8 (side mounting): derives the horizontal side face of the aimed block from the aim trace and returns the side mount cell.
	 *  1) mostly horizontal hit normal in structure-local space (|nx| >= 0.5 or |ny| >= 0.5): dominant axis + its sign = the face that was hit;
	 *  2) otherwise (top/bottom hit / zero normal): horizontal aim direction in structure-local space picks the axis, and the face is the
	 *     side facing the player (sign = -sign(dominant aim component));
	 *  3) fully vertical aim with no horizontal normal: deterministic fallback +X face (axis 0, sign +1).
	 */
	EXOWORLD_API bool VehicleSideMountFromAim(const FQuat& StructureRotation, const FVector& AimDirWorld, const FVector& HitNormalWorld,
		const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleSizeCells,
		FIntVector& OutCell, int32& OutFaceAxis, int32& OutFaceSign);

	/**
	 * Stage 5.9.4 (yaw-aware side mounting): vehicle parts are drawn / occupied rotated about their cell-box centre by their
	 * quarter-turn yaw `YawSteps` (0..3, VehicleYawQuat: pilot-seat default yaw + user rotation). The mounted cell must be chosen so the
	 * ROTATED footprint (X/Y swapped for odd yaw steps: track length stays along the vehicle travel direction) is flush against the
	 * chosen side face of the aimed block and centred along it: with RotSize = (odd ? (Base.Y, Base.X) : (Base.X, Base.Y)):
	 *   desired visual footprint min = side-mount cell computed for RotSize;
	 *   OutCell = desiredMin - floor((Base - RotSize) / 2)   (inverse of ExoStructureOps::MakeBlockFootprint's centre pivot).
	 * For cubes (wheels) and yaw 0/180 this equals VehicleSideMountCell. No lateral gap: MakeBlockFootprint(OutCell, BaseSize,
	 * VehicleYawQuat(YawSteps), true) has its inner face exactly on the aimed block face.
	 */
	EXOWORLD_API bool VehicleSideMountCellYawed(const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleBaseSizeCells,
		int32 YawSteps, int32 FaceAxis, int32 FaceSign, FIntVector& OutCell);
	/** Stage 5.9.4: VehicleSideMountFromAim with the vehicle's local quarter-turn yaw applied to the mounted footprint. */
	EXOWORLD_API bool VehicleSideMountFromAimYawed(const FQuat& StructureRotation, const FVector& AimDirWorld, const FVector& HitNormalWorld,
		const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleBaseSizeCells, int32 YawSteps,
		FIntVector& OutCell, int32& OutFaceAxis, int32& OutFaceSign);

	// ============================================================================================ Stage 5.6 hotfix #2 (BUILD-ROT vehicles yaw)
	// Vehicles are yaw-rotatable (0/90/180/270 about structure up) and their visuals / track physics pivot about the
	// cell footprint centre, not the min corner.

	/** Positive modulo of a quarter-turn yaw step count into 0..3. */
	EXOWORLD_API int32 NormalizeYawSteps(int32 Steps);

	/** Quarter-turn yaw rotation about structure +Z: FQuat(Up, Normalize(Steps) * 90 deg). */
	EXOWORLD_API FQuat VehicleYawQuat(int32 Steps);

	/**
	 * Quarter-turn yaw steps (0..3) encoded in a local rotation (e.g. the build preview UserRot): the yaw angle of
	 * FRotator(LocalRot) rounded to the nearest 90 deg; pitch/roll are ignored. +X -> 0, +Y -> 1, -X -> 2, -Y -> 3.
	 */
	EXOWORLD_API int32 YawStepsFromQuat(const FQuat& LocalRot);

	/**
	 * Default yaw steps of vehicle parts in structure S: the facing of the first complete PilotSeat block (same scan
	 * order as ExoVeh::ComputeSeatFrameLocal), projected to structure-local XY and rounded to the nearest quarter turn.
	 * No complete seat -> 0.
	 */
	EXOWORLD_API int32 VehicleDefaultYawSteps(const FExoStructure& S);

	/**
	 * Centre-pivot transform for a min-corner-pivot block of size SizeLocalCm at CellMinLocalCm yawed by Yaw:
	 * maps a mesh point p to C + Yaw * (p - C) with C = CellMinLocalCm + SizeLocalCm * 0.5 (cell footprint centre).
	 *   Rotation = Yaw, Translation = CellMinLocalCm + (SizeLocalCm * 0.5) - Yaw * (SizeLocalCm * 0.5), Scale = 1.
	 * Identity Yaw -> FTransform(Identity, CellMinLocalCm, 1) (the old min-corner transform). The cell centre C is a
	 * fixed point of the transform.
	 */
	EXOWORLD_API FTransform PivotAboutCentre(const FVector& CellMinLocalCm, const FVector& SizeLocalCm, const FQuat& Yaw);

	/** Maps a track sub-part base transform (cell min-corner frame) into the yawed, centre-pivoted frame:
	 *  Pos' = C + Yaw * (Pos - C), Rot' = Yaw * Rot, Scale unchanged (C = CellMinLocalCm + SizeLocalCm * 0.5). */
	EXOWORLD_API FTransform TransformTrackPartAroundCentre(const FTransform& Base, const FVector& CellMinLocalCm, const FVector& SizeLocalCm, const FQuat& Yaw);

	/**
	 * Track roller contact local position for an along-length coordinate BaseX (cell-local cm, base orientation):
	 * rotates the along-length offset (BaseX - CellCentre.X) about the cell centre by Yaw:
	 *   (CellCentre.X, CellCentre.Y, CellMinZ - RideHeightCm) + Yaw * (BaseX - CellCentre.X, 0, 0).
	 * Identity Yaw -> (BaseX, CellCentre.Y, CellMinZ - RideHeightCm) (the old unrotated formula).
	 */
	EXOWORLD_API FVector TrackRollerLocal(double BaseX, const FVector& CellCentreLocalCm, double CellMinZ, double RideHeightCm, const FQuat& Yaw);

	/** Selftest helper: fills Pass/Fail lines. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
