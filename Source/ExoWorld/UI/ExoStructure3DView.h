// ExoWorld UI — Stage 6.0 (Agent PANEL-3D): 3D projection widget for the player's structure.
//
// Used by the «Движение» (Movement) tab of the base / pilot panel (UI/ExoVehiclePanel.*) to render the player-built
// structure as a shaded, depth-sorted box model in an orbit camera (drag = rotate, wheel = zoom, click = pick a part).
//
// Pipeline (all pure math, headless-testable):
//   FExoStructure (+ ExoBlocks defs) -> BuildScene(): block boxes from ExoStructureOps::BlockFootprintCells, back-face
//   culled, directional-shaded, perspective-free orthographic projection through an orbit camera (yaw/pitch/zoom),
//   painter-sorted back-to-front; every face polygon is clipped to the canvas rect in software (custom verts are not
//   covered by Slate's clip stack). Selectable parts (wheels/tracks/joints/other blocks) carry the projected convex
//   hull of their 8 corners + a priority for picking.
//   PaintScene(): one FSlateDrawElement::MakeCustomVerts batch (window-space triangles, white brush) for the filled
//   faces + ExoUI::DrawLines for edges, joint indicators and the selection outline.
//
// No Construction/* files are modified by this widget; joints are read through the MECH-JOINTS API (ExoJoints.h).
#pragma once

#include "CoreMinimal.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoJoints.h"

struct FExoStructure;
struct FGeometry;

namespace ExoView3D
{
	// ------------------------------------------------------------------------------------------------ camera
	inline constexpr float DefaultYawDeg = 35.f;
	inline constexpr float DefaultPitchDeg = 25.f;
	inline constexpr float MinPitchDeg = -80.f;
	inline constexpr float MaxPitchDeg = 80.f;
	inline constexpr float MinZoom = 0.5f;
	inline constexpr float MaxZoom = 3.0f;
	inline constexpr float OrbitDegPerPx = 0.45f;

	struct FCamera
	{
		float YawDeg = DefaultYawDeg;
		float PitchDeg = DefaultPitchDeg;
		float Zoom = 1.f;
	};

	/** Clamps pitch to [-80, 80], zoom to [0.5, 3.0] and wraps yaw into [0, 360). */
	void ClampCamera(FCamera& Cam);
	/** Restores the default isometric-like view (yaw 35, pitch 25, zoom 1). */
	void ResetCamera(FCamera& Cam);
	/**
	 * Orbit basis for yaw/pitch (degrees). Yaw rotates about world +Z, pitch raises the camera above the horizon.
	 * OutToCam is the unit vector from the scene target toward the camera, OutRight/OutUp span the screen plane:
	 * OutRight = normalize(cross(UpWorld, OutToCam)); OutUp = cross(OutToCam, OutRight). All three are orthonormal.
	 */
	void CameraBasis(float YawDeg, float PitchDeg, FVector& OutRight, FVector& OutUp, FVector& OutToCam);
	/** LMB drag: horizontal pixels change yaw, vertical pixels change pitch (drag down = look more from above). */
	void ApplyOrbitDelta(FCamera& Cam, float DeltaXPx, float DeltaYPx);

	/** Auto-fit sphere radius (cm) of a block-bounds box: half diagonal * Margin (min 12.5 cm). */
	float FitRadiusCm(const FBox& BoundsCm, float Margin = 1.08f);
	/** Orthographic scale: pixels per cm so a sphere of RadiusCm fits the canvas (short side * 0.5 * Zoom). */
	float FitPxPerCm(const FCamera& Cam, float RadiusCm, float ViewW, float ViewH);

	struct FProjector
	{
		FVector Target = FVector::ZeroVector;
		FVector Right = FVector::ForwardVector;
		FVector Up = FVector::UpVector;
		FVector ToCam = FVector::ForwardVector;
		FVector2D Center = FVector2D::ZeroVector;
		float PxPerCm = 1.f;

		/** Structure-space cm -> canvas-local pixels (Y down). Depth = (P - Target) . ToCam (larger = closer to camera). */
		FVector2D Project(const FVector& P, float* OutDepth = nullptr) const;
		float DepthOf(const FVector& P) const { return static_cast<float>((P - Target) | ToCam); }
	};
	FProjector MakeProjector(const FCamera& Cam, const FVector& TargetCm, float RadiusCm, const FVector2D& CanvasCenter, float CanvasW, float CanvasH);

	// ------------------------------------------------------------------------------------------------ geometry
	struct FFace
	{
		FVector V[4];
		FVector Normal = FVector::UpVector;
	};
	/** 6 outward-facing quads of an axis-aligned box (+X, -X, +Y, -Y, +Z, -Z), corners counter-clockwise seen from outside. */
	void BuildBoxFaces(const FVector& Center, const FVector& HalfExtentCm, FFace OutFaces[6]);
	/** Directional shading factor in [0.1, 1.0] for a face normal (light from above/front-left). */
	float ShadeFace(const FVector& Normal, const FVector& LightDir);
	/** True when the outward face normal points toward the camera (orthographic back-face culling). */
	bool IsFaceVisible(const FVector& Normal, const FVector& ToCam);
	/** 2D convex hull (counter-clockwise, no duplicate closing point) of up to 16 points. Returns the hull vertex count. */
	int32 ConvexHull2D(const FVector2D* In, int32 InCount, FVector2D* Out, int32 OutCap);
	/** Point-in-convex-polygon test (either winding). */
	bool PointInConvexPoly(const FVector2D* Poly, int32 Count, const FVector2D& Q);
	/** Largest y of the polygon at x = Q.Y (unused fallback helper kept for tests: bounding test). */
	bool PointInPolyBounds(const FVector2D* Poly, int32 Count, const FVector2D& Q);
	/** Clips a convex polygon against the axis-aligned rect [RectMin, RectMax] (Sutherland-Hodgman). OutCap >= 12. */
	int32 ClipPolyToRect(const FVector2D* In, int32 InCount, FVector2D* Out, int32 OutCap, const FVector2D& RectMin, const FVector2D& RectMax);

	// ------------------------------------------------------------------------------------------------ picking
	enum class EPartKind : uint8
	{
		Block = 0,   // generic complete block (not editable here)
		Wheel,       // vehicle unit, editable in the unit card
		Track,       // vehicle unit, editable in the unit card
		Seat,        // pilot seat
		Rotor,       // joint block (ExoJoints::EExoJointKind::Rotor)
		Piston,      // joint block
		Hinge        // joint block
	};

	struct FPart2D
	{
		int32 BlockIndex = INDEX_NONE;
		EPartKind Kind = EPartKind::Block;
		FVector2D Center = FVector2D::ZeroVector; // projected block box centre
		float RadiusPx = 6.f;                     // projected half-extent (screen px)
		float Depth = 0.f;                        // depth of the block centre (larger = closer)
		FVector2D Hull[8];
		int32 HullCount = 0;
	};

	/** Picking priority: joints > wheels/tracks > seat > generic blocks. */
	int32 PickPriority(EPartKind Kind);
	inline bool IsJointKind(EPartKind Kind) { return Kind == EPartKind::Rotor || Kind == EPartKind::Piston || Kind == EPartKind::Hinge; }
	inline bool IsUnitKind(EPartKind Kind) { return Kind == EPartKind::Wheel || Kind == EPartKind::Track; }
	EPartKind PartKindForBlock(const FExoBlockDef* Def);

	/**
	 * Picks the part under P. Pass 1: parts whose projected hull contains P (or joints whose centre is within their
	 * pick radius — they are small and often sit behind a bigger neighbour's hull); the winner is the highest
	 * PickPriority, ties broken by larger depth (closer to the camera). Pass 2 (only when Pass 1 found nothing):
	 * interactive parts (priority > 0) whose centre is within max(BaseThresholdPx, RadiusPx); winner = highest
	 * priority, then nearest centre. Returns the index into Parts or INDEX_NONE (click on empty space).
	 */
	int32 HitTestParts(const TArray<FPart2D>& Parts, const FVector2D& P, float BaseThresholdPx);

	// ------------------------------------------------------------------------------------------------ colours
	/** Base (unshaded) colour of a block: material/family palette with the def tint as a subtle accent. */
	FLinearColor FamilyBaseColor(EExoBlockFamily Family, FName DefId);
	/** Applies the shading factor + selection (orange glow) and actuator (cyan) highlight to a base colour. */
	FLinearColor ShadeColor(const FLinearColor& Base, float Shade, bool bSelected, bool bActuator);

	// ------------------------------------------------------------------------------------------------ joint indicators
	/** Appends arc points (degrees, 0 = +X, counter-clockwise on screen means negative Y) to Out. */
	void AppendArc2D(TArray<FVector2D>& Out, const FVector2D& Center, float RadiusPx, float StartDeg, float SweepDeg, int32 Segments);
	/** End point of a direction indicator of LengthPx at AngleDeg (0 = up, positive = clockwise). */
	FVector2D IndicatorEnd(const FVector2D& Center, float LengthPx, float AngleDeg);

	// ------------------------------------------------------------------------------------------------ steering helpers
	/** True when a wheel block is set to "Fixed" (SteerMode == 2) and therefore does not steer. */
	bool IsWheelSteerFixed(const FExoStructure& S, int32 BlockIndex);
	/** Collects complete wheel blocks whose SteerMode is not Fixed (they still steer and need to be switched off). */
	void CollectSteeringWheels(const FExoStructure& S, TArray<int32>& OutBlocks);
	/** True when the hinge settings have the steering actuator enabled (SteerActuator >= 0.5). */
	bool IsSteerActuator(const ExoJoints::FExoJointSettings& Settings);
	/** First complete hinge block of the structure that is flagged as the steering actuator (INDEX_NONE = none). */
	int32 FindSteerActuatorBlock(const FExoStructure& S);

	// ------------------------------------------------------------------------------------------------ scene
	struct FSceneFace
	{
		FVector2D P[8];
		int32 Count = 0;
		float Depth = 0.f;
		FLinearColor Color = FLinearColor::White;
		int32 BlockIndex = INDEX_NONE;
	};

	struct FSceneIndicator
	{
		int32 BlockIndex = INDEX_NONE;
		EPartKind Kind = EPartKind::Rotor;
		FVector2D Center = FVector2D::ZeroVector; // canvas-local px
		float AngleDeg = 0.f;                     // current hinge angle / rotor angle
		float Value = 0.f;                        // rotor speed deg/s or piston extension cm
		float RadiusPx = 14.f;
		bool bActuator = false;
		bool bSelected = false;
	};

	struct FScene
	{
		uint32 Key = 0;
		FVector2D CanvasMin = FVector2D::ZeroVector;
		FVector2D CanvasSize = FVector2D::ZeroVector;
		float PxPerCm = 1.f;
		FCamera Cam;
		TArray<FSceneFace> Faces;          // visible, clipped, sorted back-to-front
		TArray<FPart2D> Parts;             // selectable parts (front-to-back after build)
		TArray<FVector2D> EdgeSegments;    // pairs: block box edges of visible faces (subtle readability lines)
		TArray<FSceneIndicator> Indicators;
		int32 FocusBlock = INDEX_NONE;     // selected unit / joint block (outline)
		bool bHasFocus = false;
		FBox BoundsCm = FBox(ForceInit);
	};

	/** Hash of everything in the structure that affects the 3D view (blocks, ids, cells, rotations, progress, vehicle/joint state). */
	uint32 HashStructure(const FExoStructure& S);
	/** Combined cache key: structure hash + camera + canvas rect + selection. */
	uint32 MakeSceneKey(uint32 StructureHash, const FCamera& Cam, const FVector2D& CanvasMin, const FVector2D& CanvasSize, int32 SelectedUnitBlock, int32 SelectedJointBlock);
	/**
	 * Rebuilds the projected scene (does not touch Out if Key matches the cached scene). SelectedUnitBlock /
	 * SelectedJointBlock drive the outline highlight; the steering actuator hinge is drawn with a cyan accent.
	 */
	void BuildScene(const FExoStructure& S, const FCamera& Cam, const FVector2D& CanvasMin, const FVector2D& CanvasSize,
		int32 SelectedUnitBlock, int32 SelectedJointBlock, uint32 InKey, FScene& Out);

	/**
	 * Paints the cached scene (custom-vert triangles in window space + lines/indicators) inside the canvas rect.
	 * Returns the number of vertices submitted to FSlateDrawElement::MakeCustomVerts (0 when nothing was submitted) and
	 * optionally reports whether the white-brush resource handle was valid (diagnostics for the live-paint log).
	 */
	int32 PaintScene(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FScene& Scene, float Scale, float TimeSec,
		const FVector2D& MousePos, bool bMouseInside, bool bOrbiting, bool* bOutHandleValid = nullptr);

	// ------------------------------------------------------------------------------------------------ self tests
	/** Pure-helper self checks (camera, projection, culling, sorting, clipping, hull, picking, steer helpers, colours). Appends failures; returns the check count. */
	int32 RunSelfTests(TArray<FString>& OutFailures);
}
