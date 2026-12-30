#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Core/ExoTypes.h"
#include "Water/ExoWaterTypes.h"
#include "ExoWaterPhysics.generated.h"

class UPrimitiveComponent;

/**
 * Stage 3 — ExoWorld water physics: buoyancy, drag and the buoyant-body component.
 *
 * Units (same as the rest of ExoWorld):
 *  - length cm, time s, mass kg, angle radians;
 *  - forces are in Unreal force units: kg * cm / s^2. One Newton = 1 kg*m/s^2 = 100 kg*cm/s^2;
 *  - torques are in kg * cm^2 / s^2;
 *  - water density is 1000 kg/m^3 = 0.001 kg/cm^3 (1 litre of water = 1 kg);
 *  - acceleration of gravity is 980 cm/s^2 (Unreal's default world gravity).
 *
 * The pure helpers in namespace ExoWaterPhysics do not depend on UObjects, water cells or
 * Chaos: they take a body description, the queried water column (FExoWaterQueryResult) and
 * the body's kinematic state, and return forces/accelerations. FExoWaterQueryResult reports
 * the free surface elevation and the column depth from surface to terrain bed, which is all
 * the model needs for the submerged fraction.
 *
 * See WATER_PHYSICS.md for the full derivation, tuning table and integration notes.
 */

/** Body description for ExoWaterPhysics::ComputeBuoyancyAndDrag (plain struct, no UObject). */
struct FExoBuoyancyBody
{
	/** Mass, kg. Density = MassKg / (VolumeCm3 * 1e-6) kg/m^3. */
	float MassKg = 25.0f;
	/** Envelope volume, cm^3 (1 m^3 = 1,000,000 cm^3). */
	float VolumeCm3 = 30000.0f;
	/**
	 * World-space vector from the geometric centre (centre of buoyancy) to the centre of mass, cm.
	 * Used for the righting torque: Torque = (-CenterOfMassOffsetCm) x BuoyancyForce.
	 * A vertical offset on an upright body produces no torque in this simplified model.
	 */
	FVector CenterOfMassOffsetCm = FVector::ZeroVector;
	/** Reference cross-section area for drag, cm^2. */
	float DragAreaCm2 = 600.0f;
	/** Quadratic drag coefficient Cd (dimensionless; ~0.5 sphere, ~1.1 tumbling chunk). */
	float WaterDragCoeff = 1.1f;
	/** Angular drag coefficient, 1/s (scales the linear angular damping torque). */
	float AngularDragCoeff = 2.5f;
	/** Reserved vertical offset (cm) added to the body centre for the submerged-fraction estimate (0 = none). */
	float FloatHeightOffsetCm = 0.0f;
	/**
	 * Vertical extent of the body, cm. 0 (default) => derived from VolumeCm3 as a cube side
	 * (VolumeCm3^(1/3)). Objects should set this from their mesh bounds for accurate surface bobbing.
	 */
	float HeightCm = 0.0f;
	/**
	 * Additional linear (Stokes-like) drag rate, 1/s. Force = -MassKg * LinearDragCoeff * sf * RelVel.
	 * Keeps slow drift stable and lets floating objects settle to the water velocity.
	 */
	float LinearDragCoeff = 0.8f;
};

/** Output of ExoWaterPhysics::ComputeBuoyancyAndDrag. All forces in kg*cm/s^2, torques kg*cm^2/s^2. */
struct FExoBuoyancyResult
{
	/** Hydrostatic (Archimedes) force, world space, upward (+Z) when submerged. */
	FVector BuoyancyForce = FVector::ZeroVector;
	/** Weight = MassKg * g, downward (-Z). Chaos applies this itself when gravity is enabled. */
	FVector WeightForce = FVector::ZeroVector;
	/** Hydrodynamic drag force (quadratic + linear), opposite to (body velocity - water velocity). */
	FVector DragForce = FVector::ZeroVector;
	/** BuoyancyForce + WeightForce + DragForce. */
	FVector NetForce = FVector::ZeroVector;
	/** NetForce / MassKg, cm/s^2. */
	FVector LinearAccelerationCmS2 = FVector::ZeroVector;
	/** Righting torque from an offset centre of mass: (-CenterOfMassOffsetCm) x BuoyancyForce. */
	FVector BuoyancyTorque = FVector::ZeroVector;
	/** Angular drag torque from the body's angular velocity (zero in the linear overload). */
	FVector AngularDragTorque = FVector::ZeroVector;
	/** Fraction (0..1) of the body's vertical extent inside the water column. */
	float SubmergedFraction = 0.0f;
	/** VolumeCm3 * SubmergedFraction. */
	float SubmergedVolumeCm3 = 0.0f;
	/** Body density = MassKg / (VolumeCm3 * 1e-6), kg/m^3. */
	float BodyDensityKgM3 = 0.0f;
	/** Density / 1000: submerged fraction at which a floating body is in equilibrium (> 1 sinks). */
	float EquilibriumSubmergedFraction = 0.0f;
	/** Linearized drag damping rate at the current relative speed, 1/s (for stability estimates / debug). */
	float DragDampingPerSec = 0.0f;
	/** True when the body is at least partly in water and its density is below water density. */
	bool bFloating = false;
	/** True when SubmergedFraction > 0. */
	bool bInWater = false;
};

namespace ExoWaterPhysics
{
	/** Density of water, kg/m^3. */
	constexpr float WaterDensityKgM3 = 1000.0f;
	/** Density of water, kg/cm^3 (0.001 kg per cm^3 = 1000 kg/m^3). */
	constexpr float WaterDensityKgPerCm3 = 0.001f;
	/** Acceleration of gravity used for buoyancy / weight, cm/s^2. */
	constexpr float GravityCmS2 = 980.0f;

	/** Density of air, kg/m^3 (reference for Air). */
	constexpr float AirDensityKgM3 = 1.2f;
	/** Light / dry wood (chips, planks, floating furniture), kg/m^3. */
	constexpr float WoodDensityKgM3 = 600.0f;
	/** Cut wood (fresh timber, axe chips), kg/m^3. */
	constexpr float CutWoodDensityKgM3 = 620.0f;
	/** Generic structural metal (steel-like), kg/m^3. */
	constexpr float MetalDensityKgM3 = 7800.0f;

	/** Default material densities, kg/m^3. Soil / sand / stone / ores mirror FExoMaterialRegistry defaults. */
	constexpr float SandDensityKgM3 = 1500.0f;
	constexpr float SoilDensityKgM3 = 1600.0f;
	constexpr float StoneDensityKgM3 = 2600.0f;
	constexpr float IronDensityKgM3 = 4300.0f;
	constexpr float CopperDensityKgM3 = 4100.0f;
	constexpr float GoldDensityKgM3 = 6600.0f;
	constexpr float SilverDensityKgM3 = 4600.0f;
	constexpr float UraniumDensityKgM3 = 6200.0f;
	constexpr float CobaltDensityKgM3 = 4900.0f;
	constexpr float PhiloniteDensityKgM3 = 3600.0f;

	/** Water density (kg/m^3). Kept as a function so tools/tests can reference one symbol. */
	EXOWORLD_API float GetWaterDensityKgM3();

	/**
	 * Default density (kg/m^3) for an ExoWorld material, used by generic buoyancy helpers.
	 * Air is 1.2; soil/sand/stone/ores mirror the material registry defaults (all > 1000 -> sink);
	 * wood helpers are the WoodDensityKgM3 / CutWoodDensityKgM3 constants (they float).
	 */
	EXOWORLD_API float GetMaterialDensityKgM3(EExoMaterial Material);

	/**
	 * Vertical extent (cm) used to estimate the submerged fraction.
	 * Uses Body.HeightCm when > 0, otherwise the side of an equal-volume cube (VolumeCm3^(1/3)).
	 */
	EXOWORLD_API float GetBodyHeightCm(const FExoBuoyancyBody& Body);

	/** Radius (cm) of the equal-volume sphere (used for angular inertia in the angular drag helper). */
	EXOWORLD_API float GetBodyReferenceRadiusCm(const FExoBuoyancyBody& Body);

	/**
	 * Fraction (0..1) of the body's vertical extent that lies inside the water column.
	 *
	 *   submergedHeight = max(0, min(BodyTop, SurfaceZ) - max(BodyBottom, BedZ))
	 *   SubmergedFraction = clamp(submergedHeight / BodyHeight, 0, 1)
	 *
	 * with BodyBottom/Top = BodyCenterZ -/+ BodyHeight/2 (+ FloatHeightOffsetCm) and
	 * BedZ = SurfaceZ - ColumnDepthCm. When the body bottom is not below the bed this is identical
	 * to the simple form clamp((SurfaceZ - (BodyCenterZ - BodyHeight/2)) / BodyHeight, 0, 1).
	 */
	EXOWORLD_API float ComputeSubmergedFraction(const FExoBuoyancyBody& Body, float BodyCenterZcm, const FExoWaterQueryResult& Water);

	/**
	 * Buoyancy + gravity + drag for one rigid body against one water column.
	 *
	 *  - Displaced volume      = VolumeCm3 * SubmergedFraction
	 *  - BuoyancyForce         = (0, 0, +rho * DisplacedVolume * g)             [rho = 0.001 kg/cm^3]
	 *  - WeightForce           = (0, 0, -MassKg * g)
	 *  - Relative velocity     = LinearVelocityCmS - Water.Velocity             (water velocity in cm/s)
	 *  - DragForce             = -RelVel * SubmergedFraction *
	 *                            (MassKg * LinearDragCoeff + 0.5 * rho * Cd * DragAreaCm2 * |RelVel|)
	 *  - NetForce              = BuoyancyForce + WeightForce + DragForce
	 *  - LinearAcceleration    = NetForce / MassKg                               (cm/s^2)
	 *  - BuoyancyTorque        = (-CenterOfMassOffsetCm) x BuoyancyForce         (righting moment about the COM)
	 *  - AngularDragTorque     = -(AngularDragCoeff * SubmergedFraction) * Inertia * AngularVelocityRadS
	 *                            (the helper below; this overload uses zero angular velocity)
	 *
	 * Quiescent equilibrium: rho * Volume * f_eq * g = MassKg * g  =>  f_eq = density / 1000.
	 * Bodies lighter than water (f_eq < 1) float with SubmergedFraction -> f_eq; heavier bodies sink with a
	 * reduced acceleration  g * (1 - 1000 / density)  and a terminal velocity set by the drag terms.
	 *
	 * @param Body             body description (mass, volume, height, drag area/coeffs)
	 * @param BodyCenterCm     world position of the body's geometric centre (= centre of buoyancy), cm
	 * @param LinearVelocityCmS world-space linear velocity of the body, cm/s
	 * @param Water            result of UExoWaterSubsystem::QueryWaterAt at the body centre
	 * @param InGravityCmS2    gravity magnitude (positive), normally ExoWaterPhysics::GravityCmS2
	 * @param Out              filled with forces / accelerations / fractions (zeroed when dry)
	 */
	EXOWORLD_API void ComputeBuoyancyAndDrag(const FExoBuoyancyBody& Body, const FVector& BodyCenterCm, const FVector& LinearVelocityCmS, const FExoWaterQueryResult& Water, float InGravityCmS2, FExoBuoyancyResult& Out);

	/**
	 * Angular drag torque (kg*cm^2/s^2) for a submerged body:
	 *   Inertia = 0.4 * MassKg * R^2  (solid sphere, R = equal-volume sphere radius)
	 *   Torque  = -AngularVelocityRadS * AngularDragCoeff * SubmergedFraction * Inertia
	 */
	EXOWORLD_API void ComputeAngularDragTorque(const FExoBuoyancyBody& Body, const FVector& AngularVelocityRadS, float SubmergedFraction, FVector& OutTorque);

	/**
	 * Stage 5.9: current push + turbulence lift from a flow sample (UExoWaterSubsystem::GetFlowAt / GetFlowAt(WorldPos, Out)).
	 *   OutForce = Mass * CurrentPushGain * SubmergedFraction * (Flow.VelocityCmS - BodyLinearVelocityCmS)
	 *            + (0, 0, Mass * TurbulenceLiftCmS2 * Flow.Aeration01 * SubmergedFraction)
	 * This is a kinematic drag-toward-current term (no 0.5*rho*Cd*A scaling) meant for vehicles / dynamic structures that
	 * want an explicit current push on top of (or instead of) the buoyancy component's relative-velocity drag. Zero when
	 * !Flow.bInWater, SubmergedFraction <= 0 or inputs are non-finite; result is bounded by MaxPushAccelCmS2 (2000 cm/s^2).
	 */
	EXOWORLD_API void ComputeCurrentPushForce(const FExoBuoyancyBody& Body, const FVector& BodyLinearVelocityCmS, const FExoWaterFlowSample& Flow, float SubmergedFraction, float CurrentPushGain, float TurbulenceLiftCmS2, FVector& OutForce);
}

/**
 * Stage 3 — UExoWaterBuoyancyComponent: drop-in buoyancy for any physics-simulating actor.
 *
 * Attach it to an actor whose root component is a UPrimitiveComponent with SimulatePhysics enabled
 * (Stage 4 buildings/floats, props, debris, test probes). Every tick it queries the water column at
 * the body centre and adds
 *
 *     BuoyancyForce + DragForce   (via UPrimitiveComponent::AddForce, kg*cm/s^2)
 *   + angular drag torque         (via AddTorqueInRadians, when bApplyAngularDrag)
 *
 * The component relies on Chaos' own gravity for the weight term (bApplyWeightForce = false), so it
 * never fights or doubles gravity. Auto-sizing: any of MassKg / VolumeCm3 / HeightCm / DragAreaCm2
 * left at 0 is derived once from the owner's root primitive bounds (and GetMass()); with
 * bUseMaterialDensity the mass is Material density * Volume. When the body is not in water (column
 * depth <= MinWaterColumnDepthCm or submerged fraction 0) no forces are applied and the tick is a
 * single water query; sleeping bodies are only woken when there is something to do (net upward
 * force or moving water), so floating objects can sleep at equilibrium.
 *
 * Typical use: MyActor->AddComponentByClass(UExoWaterBuoyancyComponent::StaticClass(), false, FTransform::Identity, false).
 */
UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent), HideCategories = (Variable, Tags, Activation, Cooking, AssetUserData, Collision))
class EXOWORLD_API UExoWaterBuoyancyComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UExoWaterBuoyancyComponent();

	virtual void BeginPlay() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	// ------------------------------------------------------------------ tunables (see FExoBuoyancyBody)
	/** Mass, kg. <= 0: taken from bUseMaterialDensity / Material density, else from the primitive's GetMass(). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body")
	float MassKg = 0.0f;

	/** Envelope volume, cm^3. <= 0: derived from the root primitive bounds (box volume * BoundsVolumeFill). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (ClampMin = "0.0"))
	float VolumeCm3 = 0.0f;

	/** Vertical extent, cm. <= 0: derived from the root primitive bounds (2 * BoxExtent.Z). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (ClampMin = "0.0"))
	float HeightCm = 0.0f;

	/** Drag cross-section, cm^2. <= 0: derived from the root primitive bounds (X*Y footprint * fill). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (ClampMin = "0.0"))
	float DragAreaCm2 = 0.0f;

	/** Quadratic drag coefficient Cd. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (ClampMin = "0.0"))
	float WaterDragCoeff = 1.1f;

	/** Linear drag rate, 1/s. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (ClampMin = "0.0"))
	float LinearDragCoeff = 0.8f;

	/** Angular drag coefficient, 1/s (0 disables torque). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (ClampMin = "0.0"))
	float AngularDragCoeff = 2.5f;

	/** Vertical offset added to the body centre for the submerged-fraction estimate, cm. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body")
	float FloatHeightOffsetCm = 0.0f;

	/** Local-space vector from the geometric centre to the centre of mass, cm (rotated to world for the righting torque). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body")
	FVector CenterOfMassOffsetCm = FVector::ZeroVector;

	/** When true, MassKg = GetMaterialDensityKgM3(Material) * VolumeCm3 * 1e-6 (ignores MassKg). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body")
	bool bUseMaterialDensity = false;

	/** Material whose default density is used when bUseMaterialDensity is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (EditCondition = "bUseMaterialDensity"))
	EExoMaterial Material = EExoMaterial::Soil;

	/** Fraction of the bounding box taken as solid volume (auto-sizing only). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Body", meta = (ClampMin = "0.05", ClampMax = "1.0"))
	float BoundsVolumeFill = 0.6f;

	// ------------------------------------------------------------------ behaviour
	/** Apply angular drag torque from the body's angular velocity. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Behaviour")
	bool bApplyAngularDrag = true;

	/**
	 * When true the component adds NetForce (buoyancy + weight + drag). Only use this when the primitive's
	 * own gravity is disabled (SetEnableGravity(false)); otherwise the weight would be applied twice.
	 * Default false: Chaos gravity supplies the weight and the component adds BuoyancyForce + DragForce.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Behaviour")
	bool bApplyWeightForce = false;

	/** Columns shallower than this (cm) are treated as dry. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Behaviour", meta = (ClampMin = "0.0"))
	float MinWaterColumnDepthCm = 1.0f;

	/** Gravity magnitude passed to the helper, cm/s^2. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water|Behaviour", meta = (ClampMin = "0.0"))
	float GravityCmS2 = ExoWaterPhysics::GravityCmS2;

	// ------------------------------------------------------------------ runtime / debug
	/** Recompute the runtime body from the owner's root primitive and the properties above. */
	void RefreshBodyFromOwner();

	/** Runtime body description (after auto-sizing). */
	const FExoBuoyancyBody& GetBody() const { return Body; }
	/** Result of the last ComputeBuoyancyAndDrag call (zeroed when dry). */
	const FExoBuoyancyResult& GetLastResult() const { return LastResult; }
	/** True when the last tick had water forces applied (submerged fraction > 0 and column deeper than MinWaterColumnDepthCm). */
	bool IsInWater() const { return bInWater; }
	/** Submerged fraction from the last tick (0..1). */
	float GetSubmergedFraction() const { return LastResult.SubmergedFraction; }
	/** True once the runtime body has been built from the owner. */
	bool IsBodyInitialized() const { return bBodyInitialized; }

	/** Forces the next tick to rebuild the runtime body (e.g. after replacing the root primitive or resizing). */
	void InvalidateBody() { bBodyInitialized = false; CachedPrimitive = nullptr; }

private:
	UPROPERTY(Transient)
	TObjectPtr<UPrimitiveComponent> CachedPrimitive;

	FExoBuoyancyBody Body;
	FExoBuoyancyResult LastResult;
	bool bBodyInitialized = false;
	bool bInWater = false;
	bool bWarnedNoPrimitive = false;
};
