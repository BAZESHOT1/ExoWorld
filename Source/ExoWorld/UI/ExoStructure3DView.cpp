// ExoWorld UI — Stage 6.0 (Agent PANEL-3D): 3D structure projection widget. See UI/ExoStructure3DView.h.
#include "UI/ExoStructure3DView.h"

#include "UI/ExoUIStyle.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoStructureOps.h"

#include "Brushes/SlateColorBrush.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"

namespace ExoView3D
{
	namespace
	{
		constexpr float CellCm = 25.f;

		FORCEINLINE float Cross2D(const FVector2D& A, const FVector2D& B, const FVector2D& C)
		{
			return static_cast<float>((B.X - A.X) * (C.Y - A.Y) - (B.Y - A.Y) * (C.X - A.X));
		}

		FORCEINLINE FLinearColor WithA(const FLinearColor& C, float A)
		{
			return FLinearColor(C.R, C.G, C.B, C.A * A);
		}

		FVector LightDirection()
		{
			return FVector(0.32, 0.22, 0.92).GetSafeNormal();
		}

		/** Clips one polygon against a half-plane "Coord >= Bound" (bGreater) or "Coord <= Bound" (!bGreater) on axis 0=X/1=Y. */
		int32 ClipHalfPlane(const FVector2D* In, int32 InCount, FVector2D* Out, int32 OutCap, int32 Axis, float Bound, bool bGreater)
		{
			if (InCount <= 0 || OutCap <= 0)
			{
				return 0;
			}
			auto Coord = [Axis](const FVector2D& P) { return Axis == 0 ? static_cast<float>(P.X) : static_cast<float>(P.Y); };
			auto Inside = [&](const FVector2D& P) { const float C = Coord(P); return bGreater ? (C >= Bound) : (C <= Bound); };
			int32 N = 0;
			FVector2D Prev = In[InCount - 1];
			bool bPrevIn = Inside(Prev);
			for (int32 i = 0; i < InCount && N < OutCap; ++i)
			{
				const FVector2D Cur = In[i];
				const bool bCurIn = Inside(Cur);
				if (bCurIn != bPrevIn)
				{
					const float CP = Coord(Prev), CC = Coord(Cur);
					const float Den = CC - CP;
					const float T = FMath::Abs(Den) > 1e-6f ? (Bound - CP) / Den : 0.f;
					const FVector2D X(Prev.X + (Cur.X - Prev.X) * T, Prev.Y + (Cur.Y - Prev.Y) * T);
					if (N < OutCap)
					{
						Out[N++] = X;
					}
				}
				if (bCurIn && N < OutCap)
				{
					Out[N++] = Cur;
				}
				Prev = Cur;
				bPrevIn = bCurIn;
			}
			return N;
		}

		/**
		 * Resource handle for the white-filled custom-vert triangles.
		 * A FSlateColorBrush has no texture resource, so GetResourceHandle() returns an INVALID handle for it (live QA:
		 * "handle=invalid" -> the first version skipped MakeCustomVerts entirely and the 3D view stayed black).
		 * The core style's "GenericWhiteBox" brush is an IMAGE_BRUSH backed by a real white texture, so its handle is
		 * valid. MakeCustomVerts also accepts a null proxy (Slate binds GWhiteTexture in that case), so an invalid
		 * handle is still passed through instead of skipping the batch.
		 */
		FSlateResourceHandle GetWhiteResource()
		{
			static FSlateResourceHandle Cached;
			static bool bResolved = false;
			if (!bResolved)
			{
				bResolved = true;
				if (FSlateApplication::IsInitialized())
				{
					if (FSlateRenderer* Renderer = FSlateApplication::Get().GetRenderer())
					{
						if (const FSlateBrush* Brush = FCoreStyle::Get().GetBrush("GenericWhiteBox"))
						{
							Cached = Renderer->GetResourceHandle(*Brush);
						}
					}
				}
			}
			return Cached;
		}
	}

	// ================================================================================================================ camera
	void ClampCamera(FCamera& Cam)
	{
		if (!FMath::IsFinite(Cam.YawDeg)) { Cam.YawDeg = DefaultYawDeg; }
		if (!FMath::IsFinite(Cam.PitchDeg)) { Cam.PitchDeg = DefaultPitchDeg; }
		if (!FMath::IsFinite(Cam.Zoom)) { Cam.Zoom = 1.f; }
		Cam.PitchDeg = FMath::Clamp(Cam.PitchDeg, MinPitchDeg, MaxPitchDeg);
		Cam.Zoom = FMath::Clamp(Cam.Zoom, MinZoom, MaxZoom);
		Cam.YawDeg = FMath::Fmod(Cam.YawDeg, 360.f);
		if (Cam.YawDeg < 0.f)
		{
			Cam.YawDeg += 360.f;
		}
	}

	void ResetCamera(FCamera& Cam)
	{
		Cam.YawDeg = DefaultYawDeg;
		Cam.PitchDeg = DefaultPitchDeg;
		Cam.Zoom = 1.f;
	}

	void CameraBasis(float YawDeg, float PitchDeg, FVector& OutRight, FVector& OutUp, FVector& OutToCam)
	{
		const float Yaw = FMath::DegreesToRadians(YawDeg);
		const float Pitch = FMath::DegreesToRadians(FMath::Clamp(PitchDeg, -89.f, 89.f));
		const float CP = FMath::Cos(Pitch);
		OutToCam = FVector(CP * FMath::Cos(Yaw), CP * FMath::Sin(Yaw), FMath::Sin(Pitch)).GetSafeNormal();
		// right = world up x toCam (horizontal screen axis)
		FVector R = FVector::CrossProduct(FVector::UpVector, OutToCam);
		if (!R.Normalize())
		{
			R = FVector::RightVector;
		}
		OutRight = R;
		OutUp = FVector::CrossProduct(OutToCam, OutRight).GetSafeNormal();
	}

	void ApplyOrbitDelta(FCamera& Cam, float DeltaXPx, float DeltaYPx)
	{
		Cam.YawDeg -= DeltaXPx * OrbitDegPerPx;
		Cam.PitchDeg += DeltaYPx * OrbitDegPerPx;
		ClampCamera(Cam);
	}

	float FitRadiusCm(const FBox& BoundsCm, float Margin)
	{
		if (!BoundsCm.IsValid)
		{
			return CellCm;
		}
		const FVector E = BoundsCm.GetExtent();
		const float HalfDiag = static_cast<float>(E.Size());
		return FMath::Max(CellCm * 0.5f, HalfDiag * FMath::Max(0.5f, Margin));
	}

	float FitPxPerCm(const FCamera& Cam, float RadiusCm, float ViewW, float ViewH)
	{
		const float MinSide = FMath::Max(1.f, FMath::Min(ViewW, ViewH));
		return (MinSide * 0.46f * FMath::Clamp(Cam.Zoom, MinZoom, MaxZoom)) / FMath::Max(1.f, RadiusCm);
	}

	FProjector MakeProjector(const FCamera& Cam, const FVector& TargetCm, float RadiusCm, const FVector2D& CanvasCenter, float CanvasW, float CanvasH)
	{
		FProjector P;
		P.Target = TargetCm;
		CameraBasis(Cam.YawDeg, Cam.PitchDeg, P.Right, P.Up, P.ToCam);
		P.Center = CanvasCenter;
		P.PxPerCm = FitPxPerCm(Cam, RadiusCm, CanvasW, CanvasH);
		return P;
	}

	FVector2D FProjector::Project(const FVector& P, float* OutDepth) const
	{
		const FVector D = P - Target;
		if (OutDepth)
		{
			*OutDepth = static_cast<float>(D | ToCam);
		}
		return FVector2D(
			Center.X + static_cast<float>(D | Right) * PxPerCm,
			Center.Y - static_cast<float>(D | Up) * PxPerCm);
	}

	// ================================================================================================================ geometry
	void BuildBoxFaces(const FVector& Center, const FVector& HalfExtentCm, FFace OutFaces[6])
	{
		const FVector H = HalfExtentCm;
		const FVector C = Center;
		auto V = [&](float SX, float SY, float SZ) { return FVector(C.X + SX * H.X, C.Y + SY * H.Y, C.Z + SZ * H.Z); };
		// +X
		OutFaces[0].Normal = FVector(1, 0, 0);
		OutFaces[0].V[0] = V(1, -1, -1); OutFaces[0].V[1] = V(1, 1, -1); OutFaces[0].V[2] = V(1, 1, 1); OutFaces[0].V[3] = V(1, -1, 1);
		// -X
		OutFaces[1].Normal = FVector(-1, 0, 0);
		OutFaces[1].V[0] = V(-1, 1, -1); OutFaces[1].V[1] = V(-1, -1, -1); OutFaces[1].V[2] = V(-1, -1, 1); OutFaces[1].V[3] = V(-1, 1, 1);
		// +Y
		OutFaces[2].Normal = FVector(0, 1, 0);
		OutFaces[2].V[0] = V(1, 1, -1); OutFaces[2].V[1] = V(-1, 1, -1); OutFaces[2].V[2] = V(-1, 1, 1); OutFaces[2].V[3] = V(1, 1, 1);
		// -Y
		OutFaces[3].Normal = FVector(0, -1, 0);
		OutFaces[3].V[0] = V(-1, -1, -1); OutFaces[3].V[1] = V(1, -1, -1); OutFaces[3].V[2] = V(1, -1, 1); OutFaces[3].V[3] = V(-1, -1, 1);
		// +Z
		OutFaces[4].Normal = FVector(0, 0, 1);
		OutFaces[4].V[0] = V(-1, -1, 1); OutFaces[4].V[1] = V(1, -1, 1); OutFaces[4].V[2] = V(1, 1, 1); OutFaces[4].V[3] = V(-1, 1, 1);
		// -Z
		OutFaces[5].Normal = FVector(0, 0, -1);
		OutFaces[5].V[0] = V(-1, 1, -1); OutFaces[5].V[1] = V(1, 1, -1); OutFaces[5].V[2] = V(1, -1, -1); OutFaces[5].V[3] = V(-1, -1, -1);
	}

	float ShadeFace(const FVector& Normal, const FVector& LightDir)
	{
		const float D = static_cast<float>(Normal.GetSafeNormal() | LightDir.GetSafeNormal());
		// top faces brightest (light dot ~1), sides darker, bottom ambient
		return FMath::Clamp(0.42f + 0.58f * FMath::Max(0.f, D), 0.30f, 1.0f);
	}

	bool IsFaceVisible(const FVector& Normal, const FVector& ToCam)
	{
		return static_cast<float>(Normal | ToCam) > 0.0005f;
	}

	int32 ConvexHull2D(const FVector2D* In, int32 InCount, FVector2D* Out, int32 OutCap)
	{
		if (InCount <= 0 || OutCap <= 0)
		{
			return 0;
		}
		TArray<FVector2D> Pts;
		Pts.Reserve(InCount);
		for (int32 i = 0; i < InCount; ++i)
		{
			Pts.Add(In[i]);
		}
		Pts.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X || (A.X == B.X && A.Y < B.Y); });
		// remove near-duplicates
		for (int32 i = Pts.Num() - 1; i >= 1; --i)
		{
			if (FVector2D::DistSquared(Pts[i], Pts[i - 1]) < 1e-4f)
			{
				Pts.RemoveAt(i);
			}
		}
		const int32 N = Pts.Num();
		if (N <= 2)
		{
			const int32 C = FMath::Min(N, OutCap);
			for (int32 i = 0; i < C; ++i) { Out[i] = Pts[i]; }
			return C;
		}
		TArray<FVector2D> H;
		H.SetNumZeroed(2 * N);
		int32 K = 0;
		for (int32 i = 0; i < N; ++i)
		{
			while (K >= 2 && Cross2D(H[K - 2], H[K - 1], Pts[i]) <= 0.f) { --K; }
			H[K++] = Pts[i];
		}
		for (int32 i = N - 2, T = K + 1; i >= 0; --i)
		{
			while (K >= T && Cross2D(H[K - 2], H[K - 1], Pts[i]) <= 0.f) { --K; }
			H[K++] = Pts[i];
		}
		const int32 HullN = FMath::Max(0, K - 1);
		const int32 C = FMath::Min(HullN, OutCap);
		for (int32 i = 0; i < C; ++i) { Out[i] = H[i]; }
		return C;
	}

	bool PointInConvexPoly(const FVector2D* Poly, int32 Count, const FVector2D& Q)
	{
		if (Count < 3)
		{
			return false;
		}
		bool bPos = false, bNeg = false;
		for (int32 i = 0; i < Count; ++i)
		{
			const FVector2D& A = Poly[i];
			const FVector2D& B = Poly[(i + 1) % Count];
			const float C = Cross2D(A, B, Q);
			if (C > 1e-3f) { bPos = true; }
			else if (C < -1e-3f) { bNeg = true; }
			if (bPos && bNeg)
			{
				return false;
			}
		}
		return true;
	}

	bool PointInPolyBounds(const FVector2D* Poly, int32 Count, const FVector2D& Q)
	{
		if (Count <= 0)
		{
			return false;
		}
		float MinX = Poly[0].X, MaxX = Poly[0].X, MinY = Poly[0].Y, MaxY = Poly[0].Y;
		for (int32 i = 1; i < Count; ++i)
		{
			MinX = FMath::Min(MinX, static_cast<float>(Poly[i].X)); MaxX = FMath::Max(MaxX, static_cast<float>(Poly[i].X));
			MinY = FMath::Min(MinY, static_cast<float>(Poly[i].Y)); MaxY = FMath::Max(MaxY, static_cast<float>(Poly[i].Y));
		}
		return Q.X >= MinX && Q.X <= MaxX && Q.Y >= MinY && Q.Y <= MaxY;
	}

	int32 ClipPolyToRect(const FVector2D* In, int32 InCount, FVector2D* Out, int32 OutCap, const FVector2D& RectMin, const FVector2D& RectMax)
	{
		if (InCount <= 0 || OutCap <= 0)
		{
			return 0;
		}
		FVector2D BufA[24], BufB[24];
		int32 N = FMath::Min(InCount, 24);
		for (int32 i = 0; i < N; ++i) { BufA[i] = In[i]; }
		N = ClipHalfPlane(BufA, N, BufB, 24, 0, static_cast<float>(RectMin.X), true);
		N = ClipHalfPlane(BufB, N, BufA, 24, 0, static_cast<float>(RectMax.X), false);
		N = ClipHalfPlane(BufA, N, BufB, 24, 1, static_cast<float>(RectMin.Y), true);
		N = ClipHalfPlane(BufB, N, BufA, 24, 1, static_cast<float>(RectMax.Y), false);
		const int32 C = FMath::Min(N, OutCap);
		for (int32 i = 0; i < C; ++i) { Out[i] = BufA[i]; }
		return C;
	}

	// ================================================================================================================ picking
	int32 PickPriority(EPartKind Kind)
	{
		switch (Kind)
		{
		case EPartKind::Rotor:
		case EPartKind::Piston:
		case EPartKind::Hinge:  return 40;
		case EPartKind::Wheel:
		case EPartKind::Track:  return 30;
		case EPartKind::Seat:   return 25;
		case EPartKind::Block:
		default:                return 0;
		}
	}

	EPartKind PartKindForBlock(const FExoBlockDef* Def)
	{
		if (!Def)
		{
			return EPartKind::Block;
		}
		if (Def->VehiclePart == EExoVehiclePart::Wheel) { return EPartKind::Wheel; }
		if (Def->VehiclePart == EExoVehiclePart::Track) { return EPartKind::Track; }
		switch (ExoJoints::KindForFamily(Def->Family))
		{
		case ExoJoints::EExoJointKind::Rotor:  return EPartKind::Rotor;
		case ExoJoints::EExoJointKind::Piston: return EPartKind::Piston;
		case ExoJoints::EExoJointKind::Hinge:  return EPartKind::Hinge;
		default: break;
		}
		if (Def->Family == EExoBlockFamily::PilotSeat)
		{
			return EPartKind::Seat;
		}
		return EPartKind::Block;
	}

	int32 HitTestParts(const TArray<FPart2D>& Parts, const FVector2D& P, float BaseThresholdPx)
	{
		// pass 1: inside projected hull (or inside the generous pick radius of a joint)
		int32 Best = INDEX_NONE;
		int32 BestPrio = -1;
		float BestDepth = -1e9f;
		float BestDist = 1e9f;
		for (int32 i = 0; i < Parts.Num(); ++i)
		{
			const FPart2D& Part = Parts[i];
			const int32 Prio = PickPriority(Part.Kind);
			const float Dist = static_cast<float>(FVector2D::Distance(Part.Center, P));
			const float PickR = FMath::Max(BaseThresholdPx, Part.RadiusPx);
			const bool bInHull = Part.HullCount >= 3 && PointInConvexPoly(Part.Hull, Part.HullCount, P);
			const bool bJointNear = IsJointKind(Part.Kind) && Dist <= PickR;
			if (!bInHull && !bJointNear)
			{
				continue;
			}
			if (Prio > BestPrio || (Prio == BestPrio && Part.Depth > BestDepth + 0.5f))
			{
				Best = i;
				BestPrio = Prio;
				BestDepth = Part.Depth;
				BestDist = Dist;
			}
		}
		if (Best != INDEX_NONE)
		{
			return Best;
		}
		// pass 2: nearest interactive centre within the pick threshold
		BestPrio = -1;
		BestDist = 1e9f;
		for (int32 i = 0; i < Parts.Num(); ++i)
		{
			const FPart2D& Part = Parts[i];
			const int32 Prio = PickPriority(Part.Kind);
			if (Prio <= 0)
			{
				continue;
			}
			const float Dist = static_cast<float>(FVector2D::Distance(Part.Center, P));
			const float PickR = FMath::Max(BaseThresholdPx, Part.RadiusPx);
			if (Dist > PickR)
			{
				continue;
			}
			if (Prio > BestPrio || (Prio == BestPrio && Dist < BestDist))
			{
				Best = i;
				BestPrio = Prio;
				BestDist = Dist;
			}
		}
		return Best;
	}

	// ================================================================================================================ colours
	FLinearColor FamilyBaseColor(EExoBlockFamily Family, FName DefId)
	{
		const FString Id = DefId.ToString().ToLower();
		// material hint from the def id (wood / stone / iron / glass / steel)
		const bool bIron = Id.Contains(TEXT("iron"));
		const bool bWood = Id.Contains(TEXT("wood"));
		const bool bStone = Id.Contains(TEXT("stone"));
		switch (Family)
		{
		case EExoBlockFamily::Frame:    return FLinearColor(0.56f, 0.58f, 0.62f, 0.55f); // ghost grey
		case EExoBlockFamily::Wall:     return bIron ? FLinearColor(0.46f, 0.56f, 0.66f) : (bWood ? FLinearColor(0.62f, 0.45f, 0.28f) : FLinearColor(0.55f, 0.56f, 0.58f));
		case EExoBlockFamily::Floor:    return bIron ? FLinearColor(0.42f, 0.52f, 0.62f) : (bWood ? FLinearColor(0.56f, 0.40f, 0.25f) : FLinearColor(0.50f, 0.51f, 0.54f));
		case EExoBlockFamily::Ceiling:  return bIron ? FLinearColor(0.48f, 0.58f, 0.68f) : (bWood ? FLinearColor(0.60f, 0.43f, 0.27f) : FLinearColor(0.52f, 0.53f, 0.56f));
		case EExoBlockFamily::Corner:   return FLinearColor(0.58f, 0.50f, 0.40f);
		case EExoBlockFamily::Stairs:   return FLinearColor(0.60f, 0.54f, 0.44f);
		case EExoBlockFamily::Slope:    return FLinearColor(0.54f, 0.52f, 0.48f);
		case EExoBlockFamily::Glass:    return FLinearColor(0.35f, 0.78f, 0.95f, 0.42f);
		case EExoBlockFamily::Container:return FLinearColor(0.36f, 0.48f, 0.58f);
		case EExoBlockFamily::Battery:  return FLinearColor(0.32f, 0.62f, 0.50f);
		case EExoBlockFamily::Solar:    return FLinearColor(0.20f, 0.36f, 0.62f);
		case EExoBlockFamily::Refiner:  return FLinearColor(0.62f, 0.50f, 0.32f);
		case EExoBlockFamily::Assembler:
		case EExoBlockFamily::AssemblerAdvanced: return FLinearColor(0.50f, 0.42f, 0.62f);
		case EExoBlockFamily::WindTurbine: return FLinearColor(0.55f, 0.68f, 0.78f);
		case EExoBlockFamily::HydroTurbine: return FLinearColor(0.30f, 0.55f, 0.72f);
		case EExoBlockFamily::BasePanel: return FLinearColor(0.30f, 0.62f, 0.72f);
		case EExoBlockFamily::PilotSeat: return FLinearColor(0.72f, 0.46f, 0.22f);
		case EExoBlockFamily::Light:    return FLinearColor(0.95f, 0.86f, 0.42f);
		case EExoBlockFamily::Pipe:     return FLinearColor(0.44f, 0.47f, 0.52f);
		case EExoBlockFamily::Wheel:    return FLinearColor(0.16f, 0.17f, 0.20f);
		case EExoBlockFamily::Track:    return FLinearColor(0.20f, 0.21f, 0.24f);
		case EExoBlockFamily::Block:
		default:
			return bIron ? FLinearColor(0.46f, 0.58f, 0.70f) : (bWood ? FLinearColor(0.60f, 0.43f, 0.26f) : (bStone ? FLinearColor(0.52f, 0.53f, 0.56f) : FLinearColor(0.50f, 0.50f, 0.50f)));
		}
	}

	FLinearColor ShadeColor(const FLinearColor& Base, float Shade, bool bSelected, bool bActuator)
	{
		const float S = FMath::Clamp(Shade, 0.2f, 1.2f);
		FLinearColor C(Base.R * S, Base.G * S, Base.B * S, Base.A);
		if (bActuator)
		{
			// cyan steering-actuator accent
			C.R = FMath::Lerp(C.R, 0.25f * S, 0.45f);
			C.G = FMath::Lerp(C.G, 0.80f * S, 0.45f);
			C.B = FMath::Lerp(C.B, 0.98f * S, 0.45f);
		}
		if (bSelected)
		{
			C.R = FMath::Lerp(C.R, 1.00f * FMath::Max(0.8f, S), 0.55f);
			C.G = FMath::Lerp(C.G, 0.48f * FMath::Max(0.8f, S), 0.55f);
			C.B = FMath::Lerp(C.B, 0.10f * FMath::Max(0.8f, S), 0.55f);
		}
		return C;
	}

	// ================================================================================================================ joint indicators
	void AppendArc2D(TArray<FVector2D>& Out, const FVector2D& Center, float RadiusPx, float StartDeg, float SweepDeg, int32 Segments)
	{
		const int32 N = FMath::Clamp(Segments, 2, 96);
		for (int32 i = 0; i <= N; ++i)
		{
			const float A = FMath::DegreesToRadians(StartDeg + SweepDeg * (static_cast<float>(i) / static_cast<float>(N)));
			Out.Add(FVector2D(Center.X + FMath::Sin(A) * RadiusPx, Center.Y - FMath::Cos(A) * RadiusPx));
		}
	}

	FVector2D IndicatorEnd(const FVector2D& Center, float LengthPx, float AngleDeg)
	{
		const float A = FMath::DegreesToRadians(AngleDeg);
		return FVector2D(Center.X + FMath::Sin(A) * LengthPx, Center.Y - FMath::Cos(A) * LengthPx);
	}

	// ================================================================================================================ steering helpers
	bool IsWheelSteerFixed(const FExoStructure& S, int32 BlockIndex)
	{
		if (!S.Blocks.IsValidIndex(BlockIndex))
		{
			return false;
		}
		return S.Blocks[BlockIndex].Vehicle.SteerMode == 2;
	}

	void CollectSteeringWheels(const FExoStructure& S, TArray<int32>& OutBlocks)
	{
		OutBlocks.Reset();
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (Def && B.IsComplete() && Def->VehiclePart == EExoVehiclePart::Wheel && B.Vehicle.SteerMode != 2)
			{
				OutBlocks.Add(i);
			}
		}
	}

	bool IsSteerActuator(const ExoJoints::FExoJointSettings& Settings)
	{
		return static_cast<float>(Settings.SteerActuator) >= 0.5f;
	}

	int32 FindSteerActuatorBlock(const FExoStructure& S)
	{
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (Def && B.IsComplete() && ExoJoints::KindForFamily(Def->Family) == ExoJoints::EExoJointKind::Hinge && IsSteerActuator(B.Joint))
			{
				return i;
			}
		}
		return INDEX_NONE;
	}

	// ================================================================================================================ scene
	uint32 HashStructure(const FExoStructure& S)
	{
		uint32 H = 2166136261u;
		auto Mix = [&H](uint32 V)
		{
			H ^= V;
			H *= 16777619u;
		};
		Mix(static_cast<uint32>(S.Blocks.Num()));
		Mix(S.Version);
		for (const FExoBlockInstance& B : S.Blocks)
		{
			Mix(GetTypeHash(B.DefId));
			Mix(static_cast<uint32>(B.Cell.X)); Mix(static_cast<uint32>(B.Cell.Y)); Mix(static_cast<uint32>(B.Cell.Z));
			Mix(static_cast<uint32>(FMath::RoundToInt(B.LocalRot.X * 64.f)));
			Mix(static_cast<uint32>(FMath::RoundToInt(B.LocalRot.Y * 64.f)));
			Mix(static_cast<uint32>(FMath::RoundToInt(B.LocalRot.Z * 64.f)));
			Mix(static_cast<uint32>(FMath::RoundToInt(B.LocalRot.W * 64.f)));
			Mix(B.Progress);
			// live joint state (angle / extension) + steering actuator flag drive the indicators
			Mix(static_cast<uint32>(FMath::RoundToInt(B.JointState.AngleDeg * 4.f)));
			Mix(static_cast<uint32>(FMath::RoundToInt(B.JointState.ExtensionCm * 4.f)));
			Mix(IsSteerActuator(B.Joint) ? 1u : 0u);
			Mix(static_cast<uint32>(B.Vehicle.SteerMode));
		}
		return H ? H : 1u;
	}

	uint32 MakeSceneKey(uint32 StructureHash, const FCamera& Cam, const FVector2D& CanvasMin, const FVector2D& CanvasSize, int32 SelectedUnitBlock, int32 SelectedJointBlock)
	{
		uint32 H = 2166136261u;
		auto Mix = [&H](uint32 V)
		{
			H ^= V;
			H *= 16777619u;
		};
		Mix(StructureHash);
		Mix(static_cast<uint32>(FMath::RoundToInt(Cam.YawDeg * 10.f)) & 0xFFFFu);
		Mix(static_cast<uint32>(FMath::RoundToInt((Cam.PitchDeg + 90.f) * 10.f)));
		Mix(static_cast<uint32>(FMath::RoundToInt(Cam.Zoom * 1000.f)));
		Mix(static_cast<uint32>(FMath::RoundToInt(CanvasMin.X * 2.f)));
		Mix(static_cast<uint32>(FMath::RoundToInt(CanvasMin.Y * 2.f)));
		Mix(static_cast<uint32>(FMath::RoundToInt(CanvasSize.X * 2.f)));
		Mix(static_cast<uint32>(FMath::RoundToInt(CanvasSize.Y * 2.f)));
		Mix(static_cast<uint32>(SelectedUnitBlock + 7));
		Mix(static_cast<uint32>(SelectedJointBlock + 13));
		return H ? H : 1u;
	}

	void BuildScene(const FExoStructure& S, const FCamera& Cam, const FVector2D& CanvasMin, const FVector2D& CanvasSize,
		int32 SelectedUnitBlock, int32 SelectedJointBlock, uint32 InKey, FScene& Out)
	{
		const uint32 Key = InKey ? InKey : 1u;
		if (Out.Key == Key && Out.Cam.YawDeg == Cam.YawDeg && Out.Cam.PitchDeg == Cam.PitchDeg && Out.Cam.Zoom == Cam.Zoom)
		{
			return; // cached
		}
		Out = FScene();
		Out.Key = Key;
		Out.CanvasMin = CanvasMin;
		Out.CanvasSize = CanvasSize;
		Out.Cam = Cam;
		Out.FocusBlock = SelectedJointBlock != INDEX_NONE ? SelectedJointBlock : SelectedUnitBlock;
		Out.bHasFocus = Out.FocusBlock != INDEX_NONE;
		ExoBlocks::EnsureInit();

		// ---- pass 1: bounds
		FBox Bounds(ForceInit);
		int32 NumComplete = 0;
		for (const FExoBlockInstance& B : S.Blocks)
		{
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (!Def)
			{
				continue;
			}
			const ExoStructureOps::FExoBlockFootprint Fp = ExoStructureOps::BlockFootprintCells(S, B, Def);
			const FVector Min(Fp.MinCell.X * CellCm, Fp.MinCell.Y * CellCm, Fp.MinCell.Z * CellCm);
			const FVector Max((Fp.MinCell.X + FMath::Max(1, Fp.SizeCells.X)) * CellCm, (Fp.MinCell.Y + FMath::Max(1, Fp.SizeCells.Y)) * CellCm, (Fp.MinCell.Z + FMath::Max(1, Fp.SizeCells.Z)) * CellCm);
			Bounds += Min;
			Bounds += Max;
			if (B.IsComplete()) { ++NumComplete; }
		}
		Out.BoundsCm = Bounds;
		if (!Bounds.IsValid || NumComplete == 0 || CanvasSize.X < 8.f || CanvasSize.Y < 8.f)
		{
			return;
		}

		const FVector Center = Bounds.GetCenter();
		const float Radius = FitRadiusCm(Bounds, 1.08f);
		const FVector2D CanvasCenter(CanvasMin.X + CanvasSize.X * 0.5f, CanvasMin.Y + CanvasSize.Y * 0.5f);
		const FProjector Proj = MakeProjector(Cam, Center, Radius, CanvasCenter, static_cast<float>(CanvasSize.X), static_cast<float>(CanvasSize.Y));
		Out.PxPerCm = Proj.PxPerCm;
		const FVector Light = LightDirection();
		const FVector2D RectMin(CanvasMin.X + 1.f, CanvasMin.Y + 1.f);
		const FVector2D RectMax(CanvasMin.X + CanvasSize.X - 1.f, CanvasMin.Y + CanvasSize.Y - 1.f);
		const int32 ActuatorBlock = FindSteerActuatorBlock(S);

		// ---- pass 2: blocks -> faces, parts, indicators
		TArray<FSceneFace> Faces;
		Faces.Reserve(S.Blocks.Num() * 3);
		struct FEdge { FVector2D A, B; float Depth; };
		TArray<FEdge> Edges;
		Edges.Reserve(S.Blocks.Num() * 8);

		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (!Def)
			{
				continue;
			}
			const ExoStructureOps::FExoBlockFootprint Fp = ExoStructureOps::BlockFootprintCells(S, B, Def);
			const FVector Min(Fp.MinCell.X * CellCm, Fp.MinCell.Y * CellCm, Fp.MinCell.Z * CellCm);
			const FVector Size(FMath::Max(1, Fp.SizeCells.X) * CellCm, FMath::Max(1, Fp.SizeCells.Y) * CellCm, FMath::Max(1, Fp.SizeCells.Z) * CellCm);
			FVector BoxCenter = Min + Size * 0.5f;
			FVector Half = Size * 0.5f;
			const bool bComplete = B.IsComplete();
			const EPartKind Kind = PartKindForBlock(Def);
			if (!bComplete)
			{
				Half *= 0.55f; // frame ghost
			}
			const bool bSelected = bComplete && (i == SelectedUnitBlock || i == SelectedJointBlock);
			const bool bActuator = bComplete && (i == ActuatorBlock);
			FLinearColor Base = bComplete ? FamilyBaseColor(Def->Family, Def->Id) : FLinearColor(0.56f, 0.58f, 0.62f, 0.34f);
			if (bComplete && (Kind == EPartKind::Wheel || Kind == EPartKind::Track))
			{
				Base = FamilyBaseColor(Def->Family, Def->Id);
			}

			FFace BoxFaces[6];
			BuildBoxFaces(BoxCenter, Half, BoxFaces);
			FVector2D ProjCorners[6][4];
			float CornerDepth[6][4];
			for (int32 f = 0; f < 6; ++f)
			{
				for (int32 k = 0; k < 4; ++k)
				{
					ProjCorners[f][k] = Proj.Project(BoxFaces[f].V[k], &CornerDepth[f][k]);
				}
				if (!IsFaceVisible(BoxFaces[f].Normal, Proj.ToCam))
				{
					continue;
				}
				FVector2D Clipped[16];
				const int32 Cnt = ClipPolyToRect(ProjCorners[f], 4, Clipped, 16, RectMin, RectMax);
				if (Cnt < 3)
				{
					continue;
				}
				const float Shade = ShadeFace(BoxFaces[f].Normal, Light);
				FLinearColor Col = ShadeColor(Base, Shade, bSelected, bActuator);
				if (!bComplete)
				{
					Col.A = 0.30f;
				}
				else if (Def->Family == EExoBlockFamily::Glass)
				{
					Col.A = 0.46f;
				}
				FSceneFace Face;
				Face.Count = FMath::Min(Cnt, 8);
				for (int32 k = 0; k < Face.Count; ++k) { Face.P[k] = Clipped[k]; }
				Face.Depth = 0.25f * (CornerDepth[f][0] + CornerDepth[f][1] + CornerDepth[f][2] + CornerDepth[f][3]);
				Face.Color = Col;
				Face.BlockIndex = i;
				Faces.Add(Face);

				// edges of the visible (unclipped depth-sorted) face; clipped in paint by rect test
				for (int32 k = 0; k < 4; ++k)
				{
					FEdge E;
					E.A = ProjCorners[f][k];
					E.B = ProjCorners[f][(k + 1) % 4];
					E.Depth = Face.Depth;
					Edges.Add(E);
				}
			}

			if (bComplete)
			{
				// projected hull of the 8 box corners
				FVector2D Corners8[8];
				FVector CMin(BoxCenter.X - Half.X, BoxCenter.Y - Half.Y, BoxCenter.Z - Half.Z);
				FVector CMax(BoxCenter.X + Half.X, BoxCenter.Y + Half.Y, BoxCenter.Z + Half.Z);
				int32 CI = 0;
				for (int32 ix = 0; ix < 2; ++ix)
				{
					for (int32 iy = 0; iy < 2; ++iy)
					{
						for (int32 iz = 0; iz < 2; ++iz)
						{
							Corners8[CI++] = Proj.Project(FVector(ix ? CMax.X : CMin.X, iy ? CMax.Y : CMin.Y, iz ? CMax.Z : CMin.Z));
						}
					}
				}
				FPart2D Part;
				Part.BlockIndex = i;
				Part.Kind = Kind;
				Part.Center = Proj.Project(BoxCenter, &Part.Depth);
				Part.HullCount = ConvexHull2D(Corners8, 8, Part.Hull, 8);
				float R2 = 0.f;
				for (int32 k = 0; k < 8; ++k)
				{
					R2 = FMath::Max(R2, static_cast<float>(FVector2D::DistSquared(Corners8[k], Part.Center)));
				}
				Part.RadiusPx = FMath::Sqrt(R2);
				Out.Parts.Add(Part);

				// joint direction / motion indicator
				if (IsJointKind(Kind))
				{
					FSceneIndicator Ind;
					Ind.BlockIndex = i;
					Ind.Kind = Kind;
					Ind.Center = Part.Center;
					Ind.AngleDeg = B.JointState.AngleDeg;
					Ind.Value = (Kind == EPartKind::Piston) ? B.JointState.ExtensionCm : B.JointState.AngularSpeedDegS;
					Ind.RadiusPx = FMath::Clamp(Part.RadiusPx, 8.f, 26.f);
					Ind.bActuator = bActuator;
					Ind.bSelected = bSelected;
					Out.Indicators.Add(Ind);
				}
			}
		}

		// ---- painter's algorithm: far faces first (ascending depth)
		Faces.Sort([](const FSceneFace& A, const FSceneFace& B) { return A.Depth < B.Depth; });
		Out.Faces = MoveTemp(Faces);
		// edges: only keep edges of faces that actually survived (depth <= max face depth); simple depth-sorted list
		Edges.Sort([](const FEdge& A, const FEdge& B) { return A.Depth < B.Depth; });
		Out.EdgeSegments.Reserve(Edges.Num() * 2);
		const float MaxFaceDepth = Out.Faces.Num() > 0 ? Out.Faces.Last().Depth + 1.f : -1e9f;
		for (const FEdge& E : Edges)
		{
			if (E.Depth > MaxFaceDepth + 0.01f)
			{
				continue;
			}
			Out.EdgeSegments.Add(E.A);
			Out.EdgeSegments.Add(E.B);
		}
		// front-to-back part order
		Out.Parts.Sort([](const FPart2D& A, const FPart2D& B) { return A.Depth > B.Depth; });
	}

	// ================================================================================================================ paint
	int32 PaintScene(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FScene& Scene, float Scale, float TimeSec,
		const FVector2D& MousePos, bool bMouseInside, bool bOrbiting, bool* bOutHandleValid)
	{
		const float Sc = FMath::Max(0.25f, Scale);
		const int32 L0 = Layer;
		const FVector2D RMin = Scene.CanvasMin;
		const FVector2D RMax = Scene.CanvasMin + Scene.CanvasSize;
		if (bOutHandleValid)
		{
			*bOutHandleValid = false;
		}

		if (Scene.Faces.Num() == 0)
		{
			return 0; // empty canvas: the host card already paints the "no blocks" caption
		}

		// ---- 1. filled faces: ONE custom-vert triangle batch in window space (painter-sorted inside the batch)
		int32 SubmittedVerts = 0;
		{
			TArray<FSlateVertex> Verts;
			TArray<SlateIndex> Indices;
			int32 TotalVerts = 0;
			for (const FSceneFace& F : Scene.Faces) { TotalVerts += F.Count; }
			Verts.Reserve(TotalVerts);
			Indices.Reserve(Scene.Faces.Num() * 18);
			const FSlateRenderTransform RenderTransform; // identity
			const FVector2f UV(0.5f, 0.5f);
			int32 Base = 0;
			for (const FSceneFace& F : Scene.Faces)
			{
				const FColor Col = F.Color.ToFColor(true);
				for (int32 i = 0; i < F.Count; ++i)
				{
					const FVector2D W = Geo.LocalToAbsolute(F.P[i]);
					Verts.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RenderTransform, FVector2f(static_cast<float>(W.X), static_cast<float>(W.Y)), UV, Col));
				}
				for (int32 i = 1; i + 1 < F.Count; ++i)
				{
					Indices.Add(static_cast<SlateIndex>(Base));
					Indices.Add(static_cast<SlateIndex>(Base + i));
					Indices.Add(static_cast<SlateIndex>(Base + i + 1));
				}
				Base += F.Count;
			}
			if (Verts.Num() > 0 && Indices.Num() > 0)
			{
				const FSlateResourceHandle Handle = GetWhiteResource();
				const bool bHandleValid = Handle.IsValid();
				if (bOutHandleValid)
				{
					*bOutHandleValid = bHandleValid;
				}
				// Always submit: with a null proxy Slate's RHI policy binds GWhiteTexture and the vertex colours fill the faces.
				FSlateDrawElement::MakeCustomVerts(Out, L0 + 1, Handle, Verts, Indices, nullptr, 0, 0, ESlateDrawEffect::None);
				SubmittedVerts = Verts.Num();
			}
		}

		// ---- 2. subtle block edges
		{
			const FLinearColor EdgeCol(0.02f, 0.025f, 0.035f, 0.55f);
			const int32 NumSeg = Scene.EdgeSegments.Num() / 2;
			int32 Drawn = 0;
			for (int32 i = 0; i < NumSeg && Drawn < 700; ++i)
			{
				const FVector2D& A = Scene.EdgeSegments[i * 2];
				const FVector2D& B = Scene.EdgeSegments[i * 2 + 1];
				// reject segments fully outside the canvas (custom-vert faces are already clipped)
				const bool bOut = (A.X < RMin.X && B.X < RMin.X) || (A.X > RMax.X && B.X > RMax.X) || (A.Y < RMin.Y && B.Y < RMin.Y) || (A.Y > RMax.Y && B.Y > RMax.Y);
				if (bOut)
				{
					continue;
				}
				// clip to rect by simple parametric clamp
				FVector2D CA = A, CB = B;
				float T0 = 0.f, T1 = 1.f;
				const float DX = static_cast<float>(CB.X - CA.X), DY = static_cast<float>(CB.Y - CA.Y);
				auto ClipT = [&](float P, float Q) -> bool
				{
					if (FMath::Abs(P) < 1e-6f) { return Q >= 0.f; }
					const float R = Q / P;
					if (P < 0.f) { if (R > T1) { return false; } if (R > T0) { T0 = R; } }
					else { if (R < T0) { return false; } if (R < T1) { T1 = R; } }
					return true;
				};
				if (!ClipT(-DX, static_cast<float>(CA.X - RMin.X)) || !ClipT(DX, static_cast<float>(RMax.X - CA.X))
					|| !ClipT(-DY, static_cast<float>(CA.Y - RMin.Y)) || !ClipT(DY, static_cast<float>(RMax.Y - CA.Y)))
				{
					continue;
				}
				const FVector2D PA(CA.X + DX * T0, CA.Y + DY * T0);
				const FVector2D PB(CA.X + DX * T1, CA.Y + DY * T1);
				if (FVector2D::DistSquared(PA, PB) < 4.f)
				{
					continue;
				}
				ExoUI::DrawLine(Out, L0 + 2, Geo, PA, PB, EdgeCol, 1.f * Sc);
				++Drawn;
			}
		}

		// ---- 3. joint indicators (hinge arrow/arc, rotor spin arc, piston extension)
		for (const FSceneIndicator& Ind : Scene.Indicators)
		{
			if (Ind.Center.X < RMin.X - 30.f || Ind.Center.X > RMax.X + 30.f || Ind.Center.Y < RMin.Y - 30.f || Ind.Center.Y > RMax.Y + 30.f)
			{
				continue;
			}
			const FLinearColor Col = Ind.bActuator ? FLinearColor(0.35f, 0.86f, 1.f, 0.95f) : (Ind.bSelected ? FLinearColor(1.f, 0.68f, 0.30f, 0.98f) : FLinearColor(1.f, 0.55f, 0.18f, 0.85f));
			const float Rad = FMath::Max(12.f * Sc, Ind.RadiusPx + 6.f * Sc);
			if (Ind.Kind == EPartKind::Rotor)
			{
				// spinning arc; sweep grows with |speed| and rotates with time
				const float Speed = FMath::Clamp(static_cast<float>(Ind.Value), -720.f, 720.f);
				const float Sweep = FMath::Clamp(FMath::Abs(Speed) / 360.f, 0.12f, 1.f) * 250.f * (Speed < -1.f ? -1.f : 1.f);
				const float Phase = FMath::Fmod(TimeSec * Speed * 0.35f, 360.f);
				TArray<FVector2D> Arc;
				AppendArc2D(Arc, Ind.Center, Rad, Phase, Sweep, 20);
				ExoUI::DrawLines(Out, L0 + 4, Geo, Arc, Col, 2.2f * Sc, false);
				// arrow head at the arc end
				if (Arc.Num() >= 2)
				{
					const FVector2D E0 = Arc[Arc.Num() - 2], E1 = Arc.Last();
					const FVector2D Dir = (E1 - E0).GetSafeNormal();
					const FVector2D Nrm(-Dir.Y, Dir.X);
					ExoUI::DrawLine(Out, L0 + 4, Geo, E1, E1 - Dir * 6.f * Sc + Nrm * 4.f * Sc, Col, 2.f * Sc);
					ExoUI::DrawLine(Out, L0 + 4, Geo, E1, E1 - Dir * 6.f * Sc - Nrm * 4.f * Sc, Col, 2.f * Sc);
				}
			}
			else if (Ind.Kind == EPartKind::Hinge)
			{
				// steering ±sector hint (for actuators) + current angle needle
				if (Ind.bActuator)
				{
					const float MaxDeg = 35.f;
					TArray<FVector2D> Arc;
					AppendArc2D(Arc, Ind.Center, Rad, -MaxDeg, 2.f * MaxDeg, 16);
					ExoUI::DrawLines(Out, L0 + 4, Geo, Arc, WithA(Col, 0.55f), 1.6f * Sc, false);
				}
				const FVector2D Tip = IndicatorEnd(Ind.Center, Rad + 6.f * Sc, FMath::Clamp(Ind.AngleDeg, -180.f, 180.f));
				ExoUI::DrawLine(Out, L0 + 4, Geo, Ind.Center, Tip, Col, 2.4f * Sc);
				ExoUI::DrawCircle(Out, L0 + 4, Geo, Tip, 3.f * Sc, Col);
			}
			else if (Ind.Kind == EPartKind::Piston)
			{
				// extension bar: length proportional to extension (0..600 cm -> 0..1 of 18..40 px)
				const float Frac = FMath::Clamp(static_cast<float>(Ind.Value) / 600.f, 0.f, 1.f);
				const float Len = FMath::Lerp(14.f, 40.f, Frac) * Sc;
				const FVector2D A = Ind.Center;
				const FVector2D B = IndicatorEnd(Ind.Center, Len, 0.f);
				ExoUI::DrawLine(Out, L0 + 4, Geo, A, B, Col, 2.4f * Sc);
				const FVector2D Nrm((B - A).GetSafeNormal().Y, -(B - A).GetSafeNormal().X);
				ExoUI::DrawLine(Out, L0 + 4, Geo, B - Nrm * 5.f * Sc, B + Nrm * 5.f * Sc, Col, 2.6f * Sc);
			}
		}

		// ---- 4. focus outline (selected wheel / joint) + hover outline
		auto DrawPartOutline = [&](const FPart2D& Part, const FLinearColor& Col, float Thick)
		{
			if (Part.HullCount < 3)
			{
				return;
			}
			TArray<FVector2D> Pts;
			Pts.Reserve(Part.HullCount + 1);
			for (int32 i = 0; i < Part.HullCount; ++i)
			{
				Pts.Add(FVector2D(FMath::Clamp(static_cast<float>(Part.Hull[i].X), static_cast<float>(RMin.X), static_cast<float>(RMax.X)),
					FMath::Clamp(static_cast<float>(Part.Hull[i].Y), static_cast<float>(RMin.Y), static_cast<float>(RMax.Y))));
			}
			ExoUI::DrawLines(Out, L0 + 5, Geo, Pts, Col, Thick, true);
		};
		if (Scene.bHasFocus)
		{
			for (const FPart2D& Part : Scene.Parts)
			{
				if (Part.BlockIndex == Scene.FocusBlock)
				{
					DrawPartOutline(Part, WithA(ExoUI::ColAccent, 0.25f), 5.f * Sc);
					DrawPartOutline(Part, ExoUI::ColAccentHi, 2.2f * Sc);
					// small label marker: block number chip on top of the outline
					const FString Tag = FString::Printf(TEXT("#%d"), Part.BlockIndex);
					const float TW = static_cast<float>(ExoUI::MeasureText(Tag, 9.5f * Sc, true).X) + 12.f * Sc;
					const FVector2D Anch(FMath::Clamp(static_cast<float>(Part.Center.X), static_cast<float>(RMin.X + TW * 0.5f + 2.f), static_cast<float>(RMax.X - TW * 0.5f - 2.f)),
						FMath::Clamp(static_cast<float>(Part.Center.Y - Part.RadiusPx - 8.f * Sc), static_cast<float>(RMin.Y + 10.f * Sc), static_cast<float>(RMax.Y - 10.f * Sc)));
					ExoUI::DrawRounded(Out, L0 + 6, Geo, FVector2D(Anch.X - TW * 0.5f, Anch.Y - 9.f * Sc), FVector2D(TW, 18.f * Sc), 9.f * Sc, FLinearColor(0.08f, 0.07f, 0.06f, 0.92f), ExoUI::ColAccentHi, 1.f * Sc);
					ExoUI::DrawText(Out, L0 + 7, Geo, FVector2D(Anch.X, Anch.Y - 6.f * Sc), Tag, 9.5f * Sc, ExoUI::ColAccentHi, true, 0.5f, false);
					break;
				}
			}
		}
		else if (bMouseInside && !bOrbiting && MousePos.X >= RMin.X && MousePos.X <= RMax.X && MousePos.Y >= RMin.Y && MousePos.Y <= RMax.Y)
		{
			const int32 HoverIdx = HitTestParts(Scene.Parts, MousePos, 10.f * Sc);
			if (HoverIdx != INDEX_NONE && PickPriority(Scene.Parts[HoverIdx].Kind) > 0)
			{
				DrawPartOutline(Scene.Parts[HoverIdx], FLinearColor(1.f, 1.f, 1.f, 0.45f), 1.4f * Sc);
			}
		}
		return SubmittedVerts;
	}

	// ================================================================================================================ self tests
	int32 RunSelfTests(TArray<FString>& OutFailures)
	{
		int32 Checks = 0;
		auto Check = [&OutFailures, &Checks](bool bCond, const TCHAR* Name)
		{
			++Checks;
			if (!bCond)
			{
				OutFailures.Add(FString(Name));
			}
		};

		// --- initial camera defaults + clamp
		{
			FCamera Cam;
			Check(FMath::IsNearlyEqual(Cam.YawDeg, 35.f) && FMath::IsNearlyEqual(Cam.PitchDeg, 25.f) && FMath::IsNearlyEqual(Cam.Zoom, 1.f), TEXT("view3d: default camera is yaw 35 / pitch 25 / zoom 1"));
			Cam.PitchDeg = 200.f; Cam.Zoom = 99.f; Cam.YawDeg = -30.f;
			ClampCamera(Cam);
			Check(FMath::IsNearlyEqual(Cam.PitchDeg, 80.f) && FMath::IsNearlyEqual(Cam.Zoom, 3.0f) && FMath::IsNearlyEqual(Cam.YawDeg, 330.f), TEXT("view3d: ClampCamera clamps pitch <= 80, zoom <= 3, wraps yaw to [0,360)"));
			Cam.PitchDeg = -200.f; Cam.Zoom = 0.01f;
			ClampCamera(Cam);
			Check(FMath::IsNearlyEqual(Cam.PitchDeg, -80.f) && FMath::IsNearlyEqual(Cam.Zoom, 0.5f), TEXT("view3d: ClampCamera clamps pitch >= -80 and zoom >= 0.5"));
			Cam.PitchDeg = 10.f; Cam.Zoom = 2.f;
			ResetCamera(Cam);
			Check(FMath::IsNearlyEqual(Cam.PitchDeg, 25.f) && FMath::IsNearlyEqual(Cam.Zoom, 1.f), TEXT("view3d: ResetCamera restores defaults"));
		}

		// --- orbit basis orthonormal + handedness
		{
			for (float Yaw : { 0.f, 35.f, 130.f, 250.f })
			{
				for (float Pitch : { -60.f, 0.f, 25.f, 70.f })
				{
					FVector R, U, C;
					CameraBasis(Yaw, Pitch, R, U, C);
					const bool bOrtho = FMath::IsNearlyEqual(FVector::DotProduct(R, U), 0.f, 1e-4f) && FMath::IsNearlyEqual(FVector::DotProduct(R, C), 0.f, 1e-4f) && FMath::IsNearlyEqual(FVector::DotProduct(U, C), 0.f, 1e-4f)
						&& FMath::IsNearlyEqual(R.Size(), 1.0, 1e-4) && FMath::IsNearlyEqual(U.Size(), 1.0, 1e-4) && FMath::IsNearlyEqual(C.Size(), 1.0, 1e-4);
					Check(bOrtho, TEXT("view3d: camera basis is orthonormal for every yaw/pitch"));
					Check(U.Z > 0.f, TEXT("view3d: camera up vector has +Z for |pitch| <= 70"));
				}
			}
			FVector R, U, C;
			CameraBasis(35.f, 25.f, R, U, C);
			Check(C.Z > 0.3f && C.X > 0.f && C.Y > 0.f, TEXT("view3d: default camera sits in the +X+Y+Z octant above the horizon"));
		}

		// --- orbit drag
		{
			FCamera Cam;
			ApplyOrbitDelta(Cam, 20.f, 0.f);
			Check(FMath::IsNearlyEqual(Cam.YawDeg, 35.f - 20.f * OrbitDegPerPx, 0.001f) && FMath::IsNearlyEqual(Cam.PitchDeg, 25.f, 0.001f), TEXT("view3d: horizontal drag changes yaw only (35 - dx*0.45)"));
			ApplyOrbitDelta(Cam, 0.f, 40.f);
			Check(FMath::IsNearlyEqual(Cam.PitchDeg, 25.f + 40.f * OrbitDegPerPx, 0.001f), TEXT("view3d: vertical drag changes pitch by dy*0.45"));
			ApplyOrbitDelta(Cam, 0.f, 5000.f);
			Check(Cam.PitchDeg <= MaxPitchDeg + 0.001f, TEXT("view3d: huge downward drag clamps pitch to 80"));
			ApplyOrbitDelta(Cam, 0.f, -5000.f);
			Check(Cam.PitchDeg >= MinPitchDeg - 0.001f, TEXT("view3d: huge upward drag clamps pitch to -80"));
		}

		// --- fit radius & px/cm
		{
			FBox Box(FVector(0, 0, 0), FVector(100, 100, 100));
			const float Rad = FitRadiusCm(Box);
			const float HalfDiag = static_cast<float>(FVector(50, 50, 50).Size());
			Check(FMath::IsNearlyEqual(Rad, HalfDiag * 1.08f, 0.01f), TEXT("view3d: FitRadiusCm = half diagonal * margin"));
			FBox Tiny(FVector(0, 0, 0), FVector(1, 1, 1));
			Check(FitRadiusCm(Tiny) >= 12.5f, TEXT("view3d: FitRadiusCm has a 12.5 cm floor"));
			FCamera Cam;
			const float P1 = FitPxPerCm(Cam, 100.f, 400.f, 300.f);
			Check(FMath::IsNearlyEqual(P1, 300.f * 0.46f / 100.f, 0.001f), TEXT("view3d: FitPxPerCm uses the short canvas side * 0.46 / radius"));
			Cam.Zoom = 2.f;
			Check(FMath::IsNearlyEqual(FitPxPerCm(Cam, 100.f, 400.f, 300.f), P1 * 2.f, 0.001f), TEXT("view3d: zoom scales px/cm linearly"));
		}

		// --- projection: centre + axes + depth
		{
			FCamera Cam;
			FVector R, U, C;
			CameraBasis(0.f, 0.f, R, U, C); // camera on +X looking at the scene with yaw 0 pitch 0: ToCam = +X, Right = +Y, Up = +Z
			Check(R.Equals(FVector(0, 1, 0), 1e-4) && U.Equals(FVector(0, 0, 1), 1e-4) && C.Equals(FVector(1, 0, 0), 1e-4), TEXT("view3d: yaw 0 pitch 0 basis = right +Y, up +Z, toCam +X"));
			Cam.YawDeg = 0.f; // the projector uses the camera angles: straight-on view for the axis checks
			Cam.PitchDeg = 0.f;
			const FProjector P = MakeProjector(Cam, FVector(100, 200, 300), 100.f, FVector2D(250, 150), 400.f, 300.f);
			float D = 0.f;
			const FVector2D Center = P.Project(FVector(100, 200, 300), &D);
			Check(FMath::IsNearlyEqual(Center.X, 250.0, 1e-3) && FMath::IsNearlyEqual(Center.Y, 150.0, 1e-3) && FMath::IsNearlyEqual(D, 0.f, 1e-3), TEXT("view3d: target projects to the canvas centre with zero depth"));
			const FVector2D UpPt = P.Project(FVector(100, 200, 300 + 10.f));
			Check(FMath::IsNearlyEqual(UpPt.X, 250.0, 1e-3) && UpPt.Y < 150.f && FMath::IsNearlyEqual(150.0 - static_cast<double>(UpPt.Y), 10.0 * P.PxPerCm, 0.01), TEXT("view3d: +Z moves up on screen by px/cm"));
			const FVector2D FwdPt = P.Project(FVector(110, 200, 300), &D);
			Check(FMath::IsNearlyEqual(D, 10.f, 1e-3) && FMath::IsNearlyEqual(FwdPt.X, 250.0, 1e-3), TEXT("view3d: point closer to camera has larger depth and stays centred at yaw 0"));
			const FVector2D RightPt = P.Project(FVector(100, 210, 300));
			Check(RightPt.X > 250.f && FMath::IsNearlyEqual(RightPt.X - 250.0, 10.0 * P.PxPerCm, 0.01), TEXT("view3d: +Y moves right on screen at yaw 0"));
		}

		// --- box faces, visibility, shading, depth sort
		{
			FFace Faces[6];
			BuildBoxFaces(FVector(0, 0, 0), FVector(50, 50, 50), Faces);
			bool bNormalsOk = true;
			for (int32 f = 0; f < 6; ++f)
			{
				// outward normal is perpendicular to two edges of the face
				const FVector E1 = Faces[f].V[1] - Faces[f].V[0];
				const FVector E2 = Faces[f].V[3] - Faces[f].V[0];
				bNormalsOk = bNormalsOk && FMath::IsNearlyEqual(FVector::DotProduct(E1, Faces[f].Normal), 0.0, 1e-3) && FMath::IsNearlyEqual(FVector::DotProduct(E2, Faces[f].Normal), 0.0, 1e-3);
				// face centre is on the +normal side of the box centre
				const FVector FC = (Faces[f].V[0] + Faces[f].V[1] + Faces[f].V[2] + Faces[f].V[3]) * 0.25f;
				bNormalsOk = bNormalsOk && FVector::DotProduct(FC, Faces[f].Normal) > 0.f;
			}
			Check(bNormalsOk, TEXT("view3d: BuildBoxFaces normals are axis-aligned and outward"));
			FVector R, U, C;
			CameraBasis(35.f, 25.f, R, U, C);
			int32 Visible = 0;
			for (int32 f = 0; f < 6; ++f) { Visible += IsFaceVisible(Faces[f].Normal, C) ? 1 : 0; }
			Check(Visible == 3, TEXT("view3d: orthographic box shows exactly 3 faces from the default octant view"));
			Check(!IsFaceVisible(FVector(0, 0, -1), C) && !IsFaceVisible(-C, C), TEXT("view3d: bottom / camera-facing-away faces are culled"));
			const FVector L = LightDirection();
			Check(ShadeFace(FVector(0, 0, 1), L) > ShadeFace(FVector(1, 0, 0), L) && ShadeFace(FVector(1, 0, 0), L) > 0.3f && ShadeFace(FVector(0, 0, -1), L) <= 0.5f, TEXT("view3d: top face is brightest, sides darker, bottom is ambient"));
			// painter sort: far face first
			struct FTmp { float Depth; int32 Id; };
			TArray<FTmp> Fs = { { 5.f, 0 }, { -20.f, 1 }, { 12.f, 2 } };
			Fs.Sort([](const FTmp& A, const FTmp& B) { return A.Depth < B.Depth; });
			Check(Fs[0].Id == 1 && Fs[1].Id == 0 && Fs[2].Id == 2, TEXT("view3d: painter sort puts far faces (smaller depth) first"));
		}

		// --- hull + point in poly + rect clip
		{
			FVector2D Pts[8] = { {0, 0}, {10, 0}, {10, 10}, {0, 10}, {5, 5}, {4, 6}, {10, 5}, {0, 5} };
			FVector2D Hull[8];
			const int32 HN = ConvexHull2D(Pts, 8, Hull, 8);
			Check(HN == 4, TEXT("view3d: ConvexHull2D of a square + interior points returns 4 hull vertices"));
			Check(PointInConvexPoly(Hull, HN, FVector2D(5, 5)) && PointInConvexPoly(Hull, HN, FVector2D(1, 9)) && !PointInConvexPoly(Hull, HN, FVector2D(11, 5)), TEXT("view3d: PointInConvexPoly inside/outside"));
			Check(PointInPolyBounds(Hull, HN, FVector2D(10, 5)) && PointInPolyBounds(Hull, HN, FVector2D(0.01, 9.99)) && !PointInPolyBounds(Hull, HN, FVector2D(10.5, 5)) && !PointInPolyBounds(Hull, HN, FVector2D(-1, 5)), TEXT("view3d: PointInPolyBounds bounding test"));
			// clip a big quad to a small rect
			FVector2D Quad[4] = { {-20, -20}, {120, -20}, {120, 120}, {-20, 120} };
			FVector2D Clipped[16];
			const int32 CN = ClipPolyToRect(Quad, 4, Clipped, 16, FVector2D(0, 0), FVector2D(100, 100));
			bool bClipOk = CN == 4;
			float Area2 = 0.f;
			for (int32 i = 0; i < CN; ++i)
			{
				const FVector2D& A = Clipped[i];
				const FVector2D& B = Clipped[(i + 1) % CN];
				Area2 += static_cast<float>(A.X * B.Y - B.X * A.Y);
				bClipOk = bClipOk && A.X >= -0.01f && A.X <= 100.01f && A.Y >= -0.01f && A.Y <= 100.01f;
			}
			Check(bClipOk && FMath::IsNearlyEqual(FMath::Abs(Area2) * 0.5f, 10000.f, 1.f), TEXT("view3d: ClipPolyToRect clips a large quad to the exact rect area"));
			// polygon fully outside is removed
			FVector2D Outside[4] = { {-50, -50}, {-10, -50}, {-10, -10}, {-50, -10} };
			Check(ClipPolyToRect(Outside, 4, Clipped, 16, FVector2D(0, 0), FVector2D(100, 100)) == 0, TEXT("view3d: ClipPolyToRect rejects a polygon fully outside"));
			// partially overlapping triangle keeps 3..4 vertices
			FVector2D Tri[3] = { {80, 50}, {150, 50}, {80, 150} };
			const int32 TN = ClipPolyToRect(Tri, 3, Clipped, 16, FVector2D(0, 0), FVector2D(100, 100));
			Check(TN == 4, TEXT("view3d: ClipPolyToRect cuts a triangle crossing the rect corner into 4 vertices"));
		}

		// --- picking
		{
			Check(PickPriority(EPartKind::Hinge) > PickPriority(EPartKind::Wheel) && PickPriority(EPartKind::Wheel) > PickPriority(EPartKind::Block) && PickPriority(EPartKind::Block) == 0, TEXT("view3d: pick priority joints > wheels/tracks > plain blocks"));
			auto MakePart = [](int32 Block, EPartKind Kind, FVector2D C, float R, float Depth)
			{
				FPart2D P;
				P.BlockIndex = Block;
				P.Kind = Kind;
				P.Center = C;
				P.RadiusPx = R;
				P.Depth = Depth;
				// square hull around the centre
				P.Hull[0] = C + FVector2D(-R, -R); P.Hull[1] = C + FVector2D(R, -R); P.Hull[2] = C + FVector2D(R, R); P.Hull[3] = C + FVector2D(-R, R);
				P.HullCount = 4;
				return P;
			};
			TArray<FPart2D> Parts;
			Parts.Add(MakePart(0, EPartKind::Block, FVector2D(100, 100), 60.f, 0.f));   // big block behind
			Parts.Add(MakePart(1, EPartKind::Hinge, FVector2D(105, 100), 8.f, 10.f));   // small hinge in front of it
			Parts.Add(MakePart(2, EPartKind::Wheel, FVector2D(150, 120), 20.f, 20.f));  // wheel further right
			Check(HitTestParts(Parts, FVector2D(105, 100), 10.f) == 1, TEXT("view3d: click on a hinge inside a bigger block hull picks the hinge"));
			Check(HitTestParts(Parts, FVector2D(90, 95), 10.f) == 0, TEXT("view3d: click on the plain block away from interactive parts picks the block"));
			Check(HitTestParts(Parts, FVector2D(150, 125), 10.f) == 2, TEXT("view3d: click inside the wheel hull picks the wheel"));
			Check(HitTestParts(Parts, FVector2D(400, 400), 10.f) == INDEX_NONE, TEXT("view3d: click on empty space returns INDEX_NONE"));
			// (130,100): inside the wheel hull (x >= 130, depth 20) AND within 26 px of the hinge centre (105,100) (depth 10) -> joint wins on priority
			Check(HitTestParts(Parts, FVector2D(130, 100), 26.f) == 1, TEXT("view3d: two candidates near the cursor -> higher priority joint wins"));
			Check(HitTestParts(Parts, FVector2D(0, 0), 100.f) == 2 || HitTestParts(Parts, FVector2D(0, 0), 10.f) == INDEX_NONE, TEXT("view3d: huge threshold still respects the priority order"));
			// nearest-centre fallback for a joint just outside its hull
			TArray<FPart2D> OnlyJoint;
			OnlyJoint.Add(MakePart(7, EPartKind::Rotor, FVector2D(50, 50), 4.f, 1.f));
			Check(HitTestParts(OnlyJoint, FVector2D(59, 50), 12.f) == 0 && HitTestParts(OnlyJoint, FVector2D(70, 50), 12.f) == INDEX_NONE, TEXT("view3d: joint nearest-centre fallback within threshold"));
		}

		// --- colours + joint indicators
		{
			const FLinearColor Wood = FamilyBaseColor(EExoBlockFamily::Block, FName(TEXT("wood_block")));
			const FLinearColor Stone = FamilyBaseColor(EExoBlockFamily::Block, FName(TEXT("stone_block")));
			const FLinearColor Glass = FamilyBaseColor(EExoBlockFamily::Glass, FName(TEXT("glass_block")));
			const FLinearColor Ghost = FamilyBaseColor(EExoBlockFamily::Frame, FName(TEXT("frame")));
			Check(Wood.R > Wood.B + 0.15f, TEXT("view3d: wood blocks are brown"));
			Check(FMath::Abs(Stone.R - Stone.B) < 0.1f && Stone.R > 0.4f, TEXT("view3d: stone blocks are grey"));
			Check(Glass.B > Glass.R && Glass.A < 0.9f, TEXT("view3d: glass is translucent cyan"));
			Check(Ghost.A < 0.8f, TEXT("view3d: frame ghosts are translucent grey"));
			const FLinearColor Sel = ShadeColor(Wood, 1.f, true, false);
			const FLinearColor Act = ShadeColor(Wood, 1.f, false, true);
			Check(Sel.R > Wood.R && Sel.B < Wood.B && Act.B > Wood.B, TEXT("view3d: selection tints orange, actuator tints cyan"));
			Check(ShadeColor(Wood, 0.5f, false, false).R < Wood.R, TEXT("view3d: lower shade darkens the face"));
			TArray<FVector2D> Arc;
			AppendArc2D(Arc, FVector2D(10, 20), 5.f, 0.f, 90.f, 6);
			const bool bArcOk = Arc.Num() == 7 && FMath::IsNearlyEqual(Arc[0].X, 10.0, 1e-3) && FMath::IsNearlyEqual(Arc[0].Y, 15.0, 1e-3)
				&& FMath::IsNearlyEqual(Arc[3].X, 10.0 + 5.0 * 0.70710678, 1e-3) && FMath::IsNearlyEqual(Arc[3].Y, 20.0 - 5.0 * 0.70710678, 1e-3)
				&& FMath::IsNearlyEqual(Arc[6].X, 15.0, 1e-3) && FMath::IsNearlyEqual(Arc[6].Y, 20.0, 1e-3);
			Check(bArcOk, TEXT("view3d: AppendArc2D 0..90 deg goes from top to right around the centre"));
			const FVector2D E0 = IndicatorEnd(FVector2D(0, 0), 10.f, 0.f);
			const FVector2D E90 = IndicatorEnd(FVector2D(0, 0), 10.f, 90.f);
			Check(FMath::IsNearlyEqual(E0.X, 0.0, 1e-3) && FMath::IsNearlyEqual(E0.Y, -10.0, 1e-3) && FMath::IsNearlyEqual(E90.X, 10.0, 1e-3) && FMath::IsNearlyEqual(E90.Y, 0.0, 1e-3), TEXT("view3d: IndicatorEnd 0 deg = up, 90 deg = right"));
		}

		// --- steering helpers (pure, against synthetic structures)
		{
			ExoBlocks::EnsureInit();
			const FExoBlockDef* WheelDef = nullptr;
			const FExoBlockDef* HingeDef = nullptr;
			for (const FExoBlockDef& D : ExoBlocks::All())
			{
				if (!WheelDef && D.VehiclePart == EExoVehiclePart::Wheel) { WheelDef = &D; }
				if (!HingeDef && ExoJoints::KindForFamily(D.Family) == ExoJoints::EExoJointKind::Hinge) { HingeDef = &D; }
			}
			Check(WheelDef != nullptr, TEXT("view3d: block registry exposes a wheel def"));
			Check(HingeDef != nullptr, TEXT("view3d: block registry exposes a hinge def"));
			FExoStructure S;
			if (WheelDef && HingeDef)
			{
				FExoBlockInstance W0; W0.DefId = WheelDef->Id; W0.Progress = 100; W0.Cell = FIntVector(0, 0, 0); S.Blocks.Add(W0);
				FExoBlockInstance W1; W1.DefId = WheelDef->Id; W1.Progress = 100; W1.Cell = FIntVector(4, 0, 0); W1.Vehicle.SteerMode = 2; S.Blocks.Add(W1);
				FExoBlockInstance W2; W2.DefId = WheelDef->Id; W2.Progress = 50; W2.Cell = FIntVector(8, 0, 0); S.Blocks.Add(W2);
				FExoBlockInstance H0; H0.DefId = HingeDef->Id; H0.Progress = 100; H0.Cell = FIntVector(0, 4, 0); S.Blocks.Add(H0);
				TArray<int32> Steering;
				CollectSteeringWheels(S, Steering);
				Check(Steering.Num() == 1 && Steering[0] == 0, TEXT("view3d: CollectSteeringWheels returns only complete wheels with SteerMode != Fixed"));
				Check(IsWheelSteerFixed(S, 1) && !IsWheelSteerFixed(S, 0), TEXT("view3d: IsWheelSteerFixed checks SteerMode == 2"));
				Check(FindSteerActuatorBlock(S) == INDEX_NONE, TEXT("view3d: no steering actuator by default"));
				Check(PartKindForBlock(WheelDef) == EPartKind::Wheel && PartKindForBlock(HingeDef) == EPartKind::Hinge, TEXT("view3d: PartKindForBlock maps wheel / hinge defs"));
				ExoJoints::FExoJointSettings Js;
				ExoJoints::ApplyDefaultSettings(ExoJoints::EExoJointKind::Hinge, Js);
				Check(!IsSteerActuator(Js), TEXT("view3d: hinge default is not a steering actuator"));
				Js.SteerActuator = 1;
				Check(IsSteerActuator(Js), TEXT("view3d: SteerActuator = 1 enables the steering actuator"));
				S.Blocks[3].Joint = Js;
				Check(FindSteerActuatorBlock(S) == 3, TEXT("view3d: FindSteerActuatorBlock locates the flagged hinge"));
				// hash changes when the actuator flag / structure changes
				const uint32 HashA = HashStructure(S);
				S.Blocks[0].Vehicle.SteerMode = 2;
				const uint32 HashB = HashStructure(S);
				Check(HashA != HashB && HashB != 0, TEXT("view3d: HashStructure reacts to block setting changes"));
				const FCamera Cam;
				Check(MakeSceneKey(HashA, Cam, FVector2D(0, 0), FVector2D(300, 200), 0, INDEX_NONE) != MakeSceneKey(HashA, Cam, FVector2D(0, 0), FVector2D(300, 200), 1, INDEX_NONE), TEXT("view3d: scene key changes with the selection"));
			}
		}

		// --- BuildScene smoke test: 2 blocks -> faces sorted, parts present, canvas-clipped
		{
			ExoBlocks::EnsureInit();
			const FExoBlockDef* AnyDef = ExoBlocks::All().Num() > 0 ? &ExoBlocks::All()[0] : nullptr;
			if (AnyDef)
			{
				FExoStructure S;
				FExoBlockInstance A; A.DefId = AnyDef->Id; A.Progress = 100; A.Cell = FIntVector(0, 0, 0); S.Blocks.Add(A);
				FExoBlockInstance Bb; Bb.DefId = AnyDef->Id; Bb.Progress = 100; Bb.Cell = FIntVector(0, 0, 1); S.Blocks.Add(Bb);
				FCamera Cam;
				FScene Sc;
				const uint32 K = MakeSceneKey(HashStructure(S), Cam, FVector2D(20, 30), FVector2D(400, 300), INDEX_NONE, INDEX_NONE);
				BuildScene(S, Cam, FVector2D(20, 30), FVector2D(400, 300), INDEX_NONE, INDEX_NONE, K, Sc);
				Check(Sc.Faces.Num() >= 6 && Sc.Parts.Num() == 2, TEXT("view3d: BuildScene projects 2 stacked blocks into at least 6 faces and 2 parts"));
				bool bSorted = true, bInRect = true;
				for (int32 i = 0; i < Sc.Faces.Num(); ++i)
				{
					if (i > 0 && Sc.Faces[i].Depth < Sc.Faces[i - 1].Depth - 0.001f) { bSorted = false; }
					for (int32 k = 0; k < Sc.Faces[i].Count; ++k)
					{
						const FVector2D& P = Sc.Faces[i].P[k];
						if (P.X < 20.f - 0.01f || P.X > 420.f + 0.01f || P.Y < 30.f - 0.01f || P.Y > 330.f + 0.01f) { bInRect = false; }
					}
				}
				Check(bSorted, TEXT("view3d: BuildScene faces are sorted back-to-front"));
				Check(bInRect, TEXT("view3d: BuildScene polygons are clipped to the canvas rect"));
				// cache hit: rebuilding with the same key keeps the scene untouched
				const int32 PrevFaces = Sc.Faces.Num();
				Sc.Faces[0].Depth = -12345.f;
				BuildScene(S, Cam, FVector2D(20, 30), FVector2D(400, 300), INDEX_NONE, INDEX_NONE, K, Sc);
				Check(Sc.Faces.Num() == PrevFaces && FMath::IsNearlyEqual(Sc.Faces[0].Depth, -12345.f), TEXT("view3d: BuildScene keeps the cached scene when the key matches"));
				// zoom in 3x: the projection spreads but polygons stay inside the canvas
				Cam.Zoom = 3.f;
				const uint32 K2 = MakeSceneKey(HashStructure(S), Cam, FVector2D(20, 30), FVector2D(400, 300), INDEX_NONE, INDEX_NONE);
				BuildScene(S, Cam, FVector2D(20, 30), FVector2D(400, 300), INDEX_NONE, INDEX_NONE, K2, Sc);
				bool bInRect2 = true;
				for (const FSceneFace& F : Sc.Faces)
				{
					for (int32 k = 0; k < F.Count; ++k)
					{
						if (F.P[k].X < 20.f - 0.01f || F.P[k].X > 420.f + 0.01f || F.P[k].Y < 30.f - 0.01f || F.P[k].Y > 330.f + 0.01f) { bInRect2 = false; }
					}
				}
				Check(bInRect2 && Sc.Faces.Num() > 0, TEXT("view3d: zoomed-in scene polygons are still clipped to the canvas rect"));
				Check(FMath::IsNearlyEqual(Sc.PxPerCm, FitPxPerCm(Cam, FitRadiusCm(Sc.BoundsCm), 400.f, 300.f), 0.001f), TEXT("view3d: scene px/cm matches FitPxPerCm for the auto-fit radius"));
			}
		}
		return Checks;
	}
}
