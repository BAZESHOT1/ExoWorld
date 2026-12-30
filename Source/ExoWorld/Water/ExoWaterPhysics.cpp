#include "Water/ExoWaterPhysics.h"

#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Water/ExoWaterSimulation.h"

namespace
{
	FORCEINLINE float SafePositive(float Value, float Fallback)
	{
		return (FMath::IsFinite(Value) && Value > 0.0f) ? Value : Fallback;
	}

	FORCEINLINE float SafeNonNegative(float Value, float Fallback)
	{
		return FMath::IsFinite(Value) ? FMath::Max(Value, 0.0f) : Fallback;
	}

	/** kg/cm^3 of water: 1000 kg/m^3 * 1e-6 m^3/cm^3 = 0.001 kg/cm^3. */
	constexpr float GWaterDensityKgPerCm3 = ExoWaterPhysics::WaterDensityKgM3 * 1.0e-6f;
}

namespace ExoWaterPhysics
{
	float GetWaterDensityKgM3()
	{
		return WaterDensityKgM3;
	}

	float GetMaterialDensityKgM3(EExoMaterial Material)
	{
		switch (Material)
		{
		case EExoMaterial::Air: return AirDensityKgM3;
		case EExoMaterial::Soil: return SoilDensityKgM3;
		case EExoMaterial::Sand: return SandDensityKgM3;
		case EExoMaterial::Stone: return StoneDensityKgM3;
		case EExoMaterial::Iron: return IronDensityKgM3;
		case EExoMaterial::Copper: return CopperDensityKgM3;
		case EExoMaterial::Gold: return GoldDensityKgM3;
		case EExoMaterial::Silver: return SilverDensityKgM3;
		case EExoMaterial::Uranium: return UraniumDensityKgM3;
		case EExoMaterial::Cobalt: return CobaltDensityKgM3;
		case EExoMaterial::Philonite: return PhiloniteDensityKgM3;
		case EExoMaterial::Count:
		default:
			return StoneDensityKgM3;
		}
	}

	float GetBodyHeightCm(const FExoBuoyancyBody& Body)
	{
		if (FMath::IsFinite(Body.HeightCm) && Body.HeightCm > 0.0f)
		{
			return Body.HeightCm;
		}
		const float Volume = SafeNonNegative(Body.VolumeCm3, 0.0f);
		return Volume > 0.0f ? FMath::Pow(Volume, 1.0f / 3.0f) : 0.0f;
	}

	float GetBodyReferenceRadiusCm(const FExoBuoyancyBody& Body)
	{
		const float Volume = SafeNonNegative(Body.VolumeCm3, 0.0f);
		if (Volume <= 0.0f)
		{
			return 0.0f;
		}
		// Equal-volume sphere: V = 4/3 pi r^3  =>  r = (3V / 4pi)^(1/3).
		return FMath::Pow(Volume * (3.0f / (4.0f * UE_PI)), 1.0f / 3.0f);
	}

	float ComputeSubmergedFraction(const FExoBuoyancyBody& Body, float BodyCenterZcm, const FExoWaterQueryResult& Water)
	{
		const float Height = GetBodyHeightCm(Body);
		const float ColumnDepth = SafeNonNegative(Water.ColumnDepthCm, 0.0f);
		if (Height <= KINDA_SMALL_NUMBER || ColumnDepth <= KINDA_SMALL_NUMBER || !FMath::IsFinite(Water.WaterSurfaceZcm) || !FMath::IsFinite(BodyCenterZcm))
		{
			return 0.0f;
		}

		const float Offset = FMath::IsFinite(Body.FloatHeightOffsetCm) ? Body.FloatHeightOffsetCm : 0.0f;
		const float CenterZ = BodyCenterZcm + Offset;
		const float SurfaceZ = Water.WaterSurfaceZcm;
		const float BedZ = SurfaceZ - ColumnDepth;
		const float BodyBottom = CenterZ - Height * 0.5f;
		const float BodyTop = CenterZ + Height * 0.5f;

		// Overlap of [BodyBottom, BodyTop] with the water column [BedZ, SurfaceZ].
		const float SubTop = FMath::Min(BodyTop, SurfaceZ);
		const float SubBottom = FMath::Max(BodyBottom, BedZ);
		const float SubmergedHeight = SubTop - SubBottom;
		if (SubmergedHeight <= 0.0f)
		{
			return 0.0f;
		}
		return FMath::Clamp(SubmergedHeight / Height, 0.0f, 1.0f);
	}

	void ComputeAngularDragTorque(const FExoBuoyancyBody& Body, const FVector& AngularVelocityRadS, float SubmergedFraction, FVector& OutTorque)
	{
		const float Mass = SafePositive(Body.MassKg, 0.0f);
		const float Fraction = FMath::IsFinite(SubmergedFraction) ? FMath::Clamp(SubmergedFraction, 0.0f, 1.0f) : 0.0f;
		const float Coefficient = SafeNonNegative(Body.AngularDragCoeff, 0.0f);
		const float Radius = GetBodyReferenceRadiusCm(Body);
		if (Mass <= 0.0f || Fraction <= 0.0f || Coefficient <= 0.0f || Radius <= 0.0f || AngularVelocityRadS.ContainsNaN())
		{
			OutTorque = FVector::ZeroVector;
			return;
		}
		// Solid sphere inertia 2/5 m r^2, scaled by the submerged fraction.
		// Units: (kg * cm^2) * (1/s) * (1/s) = kg * cm^2 / s^2.
		const float Inertia = 0.4f * Mass * Radius * Radius;
		OutTorque = -AngularVelocityRadS * (Coefficient * Fraction * Inertia);
	}

	void ComputeBuoyancyAndDrag(const FExoBuoyancyBody& Body, const FVector& BodyCenterCm, const FVector& LinearVelocityCmS, const FExoWaterQueryResult& Water, float InGravityCmS2, FExoBuoyancyResult& Out)
	{
		Out = FExoBuoyancyResult();

		const float Mass = SafePositive(Body.MassKg, 1.0e-4f);
		const float Volume = SafeNonNegative(Body.VolumeCm3, 0.0f);
		const float Height = GetBodyHeightCm(Body);
		const float Gravity = SafeNonNegative(InGravityCmS2, GravityCmS2);
		const float ColumnDepth = SafeNonNegative(Water.ColumnDepthCm, 0.0f);
		if (Volume <= 0.0f || Height <= 0.0f || ColumnDepth <= 0.0f)
		{
			return;
		}

		// Density: kg / (cm^3 * 1e-6) = kg/m^3.
		const float Density = Mass / (Volume * 1.0e-6f);
		Out.BodyDensityKgM3 = Density;
		Out.EquilibriumSubmergedFraction = Density / WaterDensityKgM3;

		const float Fraction = ComputeSubmergedFraction(Body, static_cast<float>(BodyCenterCm.Z), Water);
		Out.SubmergedFraction = Fraction;
		Out.SubmergedVolumeCm3 = Volume * Fraction;
		Out.WeightForce = FVector(0.0f, 0.0f, -Mass * Gravity);

		if (Fraction <= 0.0f)
		{
			Out.NetForce = Out.WeightForce;
			Out.LinearAccelerationCmS2 = FVector(0.0f, 0.0f, -Gravity);
			Out.bFloating = false;
			Out.bInWater = false;
			return;
		}

		Out.bInWater = true;

		// Archimedes: F = rho_water * displaced volume * g, straight up.
		const float BuoyancyMagnitude = GWaterDensityKgPerCm3 * Out.SubmergedVolumeCm3 * Gravity;
		Out.BuoyancyForce = FVector(0.0f, 0.0f, BuoyancyMagnitude);

		// Drag relative to the moving water column.
		FVector RelativeVelocity = LinearVelocityCmS - Water.Velocity;
		if (RelativeVelocity.ContainsNaN())
		{
			RelativeVelocity = LinearVelocityCmS.ContainsNaN() ? FVector::ZeroVector : LinearVelocityCmS;
		}
		const float RelativeSpeed = static_cast<float>(RelativeVelocity.Size());
		const float DragCoeff = SafeNonNegative(Body.WaterDragCoeff, 0.0f);
		const float DragArea = SafeNonNegative(Body.DragAreaCm2, 0.0f);
		const float LinearCoeff = SafeNonNegative(Body.LinearDragCoeff, 0.0f);

		// Quadratic drag rate: 0.5 * rho * Cd * A * |v| * sf   [kg/s]
		// Linear drag rate:     Mass * LinearDragCoeff * sf     [kg/s]
		// F = -RelVel * (quadratic rate + linear rate)          [kg*cm/s^2]
		const float QuadraticRate = 0.5f * GWaterDensityKgPerCm3 * DragCoeff * DragArea * RelativeSpeed * Fraction;
		const float LinearRate = Mass * LinearCoeff * Fraction;
		const float TotalRate = QuadraticRate + LinearRate;
		Out.DragForce = -RelativeVelocity * TotalRate;
		Out.DragDampingPerSec = TotalRate / Mass;

		Out.NetForce = Out.BuoyancyForce + Out.WeightForce + Out.DragForce;
		Out.LinearAccelerationCmS2 = Out.NetForce / Mass;

		// Buoyancy acts at the geometric centre; weight acts at the centre of mass. Taking moments about
		// the COM: Torque = (Center - COM) x Buoyancy = (-CenterOfMassOffset) x Buoyancy.
		Out.BuoyancyTorque = FVector::CrossProduct(-Body.CenterOfMassOffsetCm, Out.BuoyancyForce);

		// Linear overload: the body's angular velocity is unknown, so only report zero angular torque.
		Out.AngularDragTorque = FVector::ZeroVector;

		// A body lighter than water is a floater (it will rise to its equilibrium submerged fraction).
		Out.bFloating = FMath::IsFinite(Density) && Density < WaterDensityKgM3;
	}

	// Stage 5.9: current push + aeration turbulence lift from a flow sample (see header).
	void ComputeCurrentPushForce(const FExoBuoyancyBody& Body, const FVector& BodyLinearVelocityCmS, const FExoWaterFlowSample& Flow, float SubmergedFraction, float CurrentPushGain, float TurbulenceLiftCmS2, FVector& OutForce)
	{
		OutForce = FVector::ZeroVector;
		const float Mass = SafePositive(Body.MassKg, 0.0f);
		const float Fraction = FMath::IsFinite(SubmergedFraction) ? FMath::Clamp(SubmergedFraction, 0.0f, 1.0f) : 0.0f;
		if (!Flow.bInWater || Mass <= 0.0f || Fraction <= 0.0f || Flow.VelocityCmS.ContainsNaN())
		{
			return;
		}
		const FVector BodyVel = BodyLinearVelocityCmS.ContainsNaN() ? FVector::ZeroVector : BodyLinearVelocityCmS;
		const float Gain = SafeNonNegative(CurrentPushGain, 1.0f);
		const float Lift = SafeNonNegative(TurbulenceLiftCmS2, 0.0f);
		FVector Force = (Flow.VelocityCmS - BodyVel) * (Mass * Gain * Fraction);
		Force.Z += Mass * Lift * FMath::Clamp(FMath::IsFinite(Flow.Aeration01) ? Flow.Aeration01 : 0.0f, 0.0f, 1.0f) * Fraction;
		// Bound the acceleration to 2000 cm/s^2 so turbulent spikes can never launch a body.
		const float MaxAccel = 2000.0f;
		const float Accel = static_cast<float>(Force.Size()) / Mass;
		if (Accel > MaxAccel)
		{
			Force *= MaxAccel / Accel;
		}
		OutForce = Force;
	}
}

// ============================================================================ UExoWaterBuoyancyComponent

UExoWaterBuoyancyComponent::UExoWaterBuoyancyComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	PrimaryComponentTick.TickGroup = TG_PrePhysics;
	bAutoActivate = true;
}

void UExoWaterBuoyancyComponent::BeginPlay()
{
	Super::BeginPlay();
	RefreshBodyFromOwner();
}

void UExoWaterBuoyancyComponent::RefreshBodyFromOwner()
{
	bBodyInitialized = false;
	CachedPrimitive = nullptr;

	AActor* Owner = GetOwner();
	UPrimitiveComponent* Prim = Owner ? Cast<UPrimitiveComponent>(Owner->GetRootComponent()) : nullptr;
	if (!Prim)
	{
		if (!bWarnedNoPrimitive)
		{
			bWarnedNoPrimitive = true;
			UE_LOG(LogTemp, Verbose, TEXT("UExoWaterBuoyancyComponent on %s: owner has no root UPrimitiveComponent; buoyancy disabled."), *GetNameSafe(Owner));
		}
		return;
	}
	bWarnedNoPrimitive = false;

	// World-space half extents of the root primitive (calc on demand when the bounds are not valid yet).
	FVector Extent = Prim->Bounds.BoxExtent;
	if (Extent.ContainsNaN() || Extent.SizeSquared() <= 1.0e-4)
	{
		const FBoxSphereBounds LocalWorldBounds = Prim->CalcBounds(Prim->GetComponentTransform());
		Extent = LocalWorldBounds.BoxExtent;
	}
	Extent.X = FMath::Max(FMath::Abs(Extent.X), 0.5);
	Extent.Y = FMath::Max(FMath::Abs(Extent.Y), 0.5);
	Extent.Z = FMath::Max(FMath::Abs(Extent.Z), 0.5);
	const FVector Dim = Extent * 2.0;
	const float Fill = FMath::Clamp(FMath::IsFinite(BoundsVolumeFill) ? BoundsVolumeFill : 0.6f, 0.05f, 1.0f);

	FExoBuoyancyBody NewBody;
	NewBody.VolumeCm3 = (FMath::IsFinite(VolumeCm3) && VolumeCm3 > 0.0f) ? VolumeCm3 : FMath::Max(static_cast<float>(Dim.X * Dim.Y * Dim.Z) * Fill, 100.0f);
	NewBody.HeightCm = (FMath::IsFinite(HeightCm) && HeightCm > 0.0f) ? HeightCm : FMath::Max(static_cast<float>(Dim.Z), 5.0f);
	NewBody.DragAreaCm2 = (FMath::IsFinite(DragAreaCm2) && DragAreaCm2 > 0.0f) ? DragAreaCm2 : FMath::Max(static_cast<float>(Dim.X * Dim.Y) * Fill, 10.0f);

	if (bUseMaterialDensity)
	{
		NewBody.MassKg = ExoWaterPhysics::GetMaterialDensityKgM3(Material) * NewBody.VolumeCm3 * 1.0e-6f;
	}
	else if (FMath::IsFinite(MassKg) && MassKg > 0.0f)
	{
		NewBody.MassKg = MassKg;
	}
	else
	{
		// Let Chaos tell us the mass of the body (kg); fall back to water density * volume.
		const float PrimitiveMass = Prim->GetMass();
		NewBody.MassKg = (FMath::IsFinite(PrimitiveMass) && PrimitiveMass > 0.001f)
			? PrimitiveMass
			: ExoWaterPhysics::WaterDensityKgM3 * NewBody.VolumeCm3 * 1.0e-6f;
	}

	NewBody.CenterOfMassOffsetCm = CenterOfMassOffsetCm.ContainsNaN() ? FVector::ZeroVector : CenterOfMassOffsetCm;
	NewBody.WaterDragCoeff = SafeNonNegative(WaterDragCoeff, 1.1f);
	NewBody.LinearDragCoeff = SafeNonNegative(LinearDragCoeff, 0.8f);
	NewBody.AngularDragCoeff = SafeNonNegative(AngularDragCoeff, 2.5f);
	NewBody.FloatHeightOffsetCm = FMath::IsFinite(FloatHeightOffsetCm) ? FloatHeightOffsetCm : 0.0f;

	Body = NewBody;
	CachedPrimitive = Prim;
	bBodyInitialized = true;
}

void UExoWaterBuoyancyComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (!bBodyInitialized || CachedPrimitive == nullptr)
	{
		RefreshBodyFromOwner();
	}
	UPrimitiveComponent* Prim = CachedPrimitive.Get();
	if (!Prim || !Prim->IsSimulatingPhysics())
	{
		bInWater = false;
		LastResult = FExoBuoyancyResult();
		return;
	}

	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water)
	{
		bInWater = false;
		LastResult = FExoBuoyancyResult();
		return;
	}

	// Local-space offset (geometry centre -> COM) rotated with the body; body centre = COM - offset.
	const FVector WorldOffset = Prim->GetComponentQuat().RotateVector(Body.CenterOfMassOffsetCm);
	const FVector BodyCenterCm = Prim->GetCenterOfMass() - WorldOffset;

	const FExoWaterQueryResult Query = Water->QueryWaterAt(BodyCenterCm);
	if (Query.ColumnDepthCm <= MinWaterColumnDepthCm)
	{
		bInWater = false;
		LastResult = FExoBuoyancyResult();
		return;
	}

	FExoBuoyancyResult Result;
	ExoWaterPhysics::ComputeBuoyancyAndDrag(Body, BodyCenterCm, Prim->GetPhysicsLinearVelocity(), Query, GravityCmS2, Result);

	// Keep the world-space offset in the body for the torque calculation (the helper expects world space).
	// ComputeBuoyancyAndDrag already used Body.CenterOfMassOffsetCm; when it is non-zero and the body is
	// rotated, redo the torque with the rotated offset so the righting moment uses the true lever arm.
	if (!WorldOffset.IsNearlyZero(0.01f) && !Body.CenterOfMassOffsetCm.IsNearlyZero(0.01f))
	{
		Result.BuoyancyTorque = FVector::CrossProduct(-WorldOffset, Result.BuoyancyForce);
	}

	LastResult = Result;
	bInWater = Result.bInWater;
	if (!Result.bInWater)
	{
		return;
	}

	const FVector Force = Result.BuoyancyForce + Result.DragForce + (bApplyWeightForce ? Result.WeightForce : FVector::ZeroVector);
	if (!Force.ContainsNaN() && !Force.IsNearlyZero(0.01f))
	{
		// Sleeping bodies ignore forces: wake them only when there is a real push (rising floater, drag, current).
		if (!Prim->IsAnyRigidBodyAwake())
		{
			Prim->WakeAllRigidBodies();
		}
		Prim->AddForce(Force, NAME_None, false);
	}

	if (bApplyAngularDrag && Body.AngularDragCoeff > 0.0f)
	{
		FVector Torque;
		ExoWaterPhysics::ComputeAngularDragTorque(Body, Prim->GetPhysicsAngularVelocityInRadians(), Result.SubmergedFraction, Torque);
		if (!Torque.IsNearlyZero(0.01f))
		{
			if (!Prim->IsAnyRigidBodyAwake())
			{
				Prim->WakeAllRigidBodies();
			}
			Prim->AddTorqueInRadians(Torque, NAME_None, false);
		}
	}
}
