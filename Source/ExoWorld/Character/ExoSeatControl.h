// ExoWorld Stage 5.8 (Agent SEAT-CTRL) — pure pilot-seat control helpers (no UObject / world deps).
//
// Covers:
//  - seat forward derivation (seat block LocalRot +X -> world yaw; structure yaw + seat local yaw),
//  - seated look math (look is stored as yaw/pitch offsets RELATIVE to the seat frame, pitch clamped to +/-85 deg),
//    sit snap (seat forward, pitch 0), stand restore (keep horizontal look yaw, level pitch),
//  - K pilot-panel toggle state machine (seated + K + not blocked -> open/close; chat/pause/menu/modals block it),
//  - vehicle-part detection at the input layer (complete Wheel OR Track blocks) and WASD/Space -> (throttle, steer, brake).
//
// Runtime callers: AExoPlayerController (UpdateSeatedCamera / AddSeatedLookInput / UpdateVehicleDrivingInput) and
// UExoUISubsystem::Tick (K toggle). Self-tests: ExoSeat::SelfTests(OutPass, OutFail) — append to any suite that collects
// FString labels (e.g. the Stage 5.5 helper block in ExoSelfTestCommandlet.cpp next to ExoVeh::SelfTests(P55, F55)).
#pragma once

#include "CoreMinimal.h"

namespace ExoSeat
{
	// ==================================================================================== tuning constants
	/** Seated look pitch limit (deg) — same range as the walking first-person camera (LookPitchLimitDegrees = 85). */
	inline constexpr float LookPitchLimitDeg = 85.0f;
	/** Pitch (deg) applied when sitting down: level view along the seat forward. */
	inline constexpr float SitPitchDeg = 0.0f;
	/** Pitch (deg) applied when standing up: level walking view, horizontal yaw kept. */
	inline constexpr float StandPitchDeg = 0.0f;

	// ==================================================================================== angle helpers
	/** Wraps an angle to (-180, 180]. */
	inline float NormalizeYawDeg(float YawDeg)
	{
		if (!FMath::IsFinite(YawDeg))
		{
			return 0.0f;
		}
		float Y = FMath::Fmod(YawDeg, 360.0f);
		if (Y > 180.0f)
		{
			Y -= 360.0f;
		}
		if (Y <= -180.0f)
		{
			Y += 360.0f;
		}
		return Y;
	}

	/**
	 * Horizontal yaw (deg) of a forward vector (pitch / tilt projected out). Falls back to FallbackYawDeg when the
	 * vector is vertical or zero (degenerate seat rotation).
	 */
	inline float ForwardYawDeg(const FVector& Forward, float FallbackYawDeg = 0.0f)
	{
		const float X = static_cast<float>(Forward.X);
		const float Y = static_cast<float>(Forward.Y);
		if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || (X * X + Y * Y) < 1.0e-8f)
		{
			return NormalizeYawDeg(FallbackYawDeg);
		}
		return NormalizeYawDeg(FMath::RadiansToDegrees(FMath::Atan2(Y, X)));
	}

	/**
	 * World yaw (deg) of the pilot seat look direction: structure yaw + seat local forward yaw.
	 * Seat local forward = seat block LocalRot.RotateVector(+X) (see ExoVeh::ComputeSeatFrameLocal — same axis).
	 */
	inline float SeatWorldForwardYawDeg(float StructureYawDeg, float SeatLocalForwardYawDeg)
	{
		return NormalizeYawDeg(StructureYawDeg + SeatLocalForwardYawDeg);
	}

	// ==================================================================================== seated look math
	/** Look direction relative to the seat frame: yaw around the seat up axis, pitch around the seat right axis. */
	struct FLookOffset
	{
		/** Look yaw relative to the seat forward (deg, + = right / clockwise from above, same sense as FRotator::Yaw). */
		float YawDeg = 0.0f;
		/** Look pitch relative to level (deg, + = up, same sense as FRotator::Pitch). */
		float PitchDeg = 0.0f;
	};

	inline float ClampPitchDeg(float PitchDeg, float PitchLimitDeg = LookPitchLimitDeg)
	{
		const float Limit = FMath::Clamp(PitchLimitDeg, 0.0f, 89.0f);
		return FMath::Clamp(PitchDeg, -Limit, Limit);
	}

	/** Wraps the relative yaw and clamps the pitch to +/- PitchLimitDeg. */
	inline FLookOffset ClampLookOffset(FLookOffset In, float PitchLimitDeg = LookPitchLimitDeg)
	{
		FLookOffset Out;
		Out.YawDeg = NormalizeYawDeg(In.YawDeg);
		Out.PitchDeg = ClampPitchDeg(In.PitchDeg, PitchLimitDeg);
		return Out;
	}

	/** World control rotation = seat world yaw + relative look offsets (pitch clamped, roll 0). */
	inline FRotator ComposeSeatedView(float SeatWorldYawDeg, FLookOffset Offset, float PitchLimitDeg = LookPitchLimitDeg)
	{
		const FLookOffset Clamped = ClampLookOffset(Offset, PitchLimitDeg);
		return FRotator(Clamped.PitchDeg, NormalizeYawDeg(SeatWorldYawDeg + Clamped.YawDeg), 0.0f);
	}

	/** Inverse of ComposeSeatedView: relative look offsets of a world control rotation against the seat world yaw. */
	inline FLookOffset ExtractLookOffset(float SeatWorldYawDeg, const FRotator& ControlRot, float PitchLimitDeg = LookPitchLimitDeg)
	{
		FLookOffset Out;
		Out.YawDeg = NormalizeYawDeg(ControlRot.Yaw - SeatWorldYawDeg);
		Out.PitchDeg = ClampPitchDeg(FRotator::NormalizeAxis(ControlRot.Pitch), PitchLimitDeg);
		return Out;
	}

	/** Mouse look delta (deg, sensitivity already applied) added to the relative look offsets; pitch stays clamped. */
	inline FLookOffset ApplyLookDelta(FLookOffset Offset, float DeltaYawDeg, float DeltaPitchDeg, float PitchLimitDeg = LookPitchLimitDeg)
	{
		if (!FMath::IsFinite(DeltaYawDeg))
		{
			DeltaYawDeg = 0.0f;
		}
		if (!FMath::IsFinite(DeltaPitchDeg))
		{
			DeltaPitchDeg = 0.0f;
		}
		FLookOffset Next;
		Next.YawDeg = Offset.YawDeg + DeltaYawDeg;
		Next.PitchDeg = Offset.PitchDeg + DeltaPitchDeg;
		return ClampLookOffset(Next, PitchLimitDeg);
	}

	/**
	 * Stage 6.0 (SEAT-HUD): seated mouse look delta (deg) from the raw "Turn" / "LookUp" axis values, computed EXACTLY
	 * like the walking path: on foot AExoPlayerCharacter calls AddControllerYawInput(Value * Sens) /
	 * AddControllerPitchInput(Value * Sens), and APlayerController scales those by InputYawScale_DEPRECATED /
	 * InputPitchScale_DEPRECATED when UInputSettings::bEnableLegacyInputScales is on (DefaultInput.ini: true;
	 * BaseGame.ini: InputYawScale=+2.5, InputPitchScale=-2.5). "LookUp" is mapped to MouseY with Scale=-1, so mouse-up
	 * yields a NEGATIVE axis value and the negative pitch scale turns it into a POSITIVE (look up) pitch delta; mouse-right
	 * yields Turn > 0 -> positive yaw (look right). The old seated path fed the raw axis value straight into the pitch
	 * offset, which both inverted the pitch (mouse up looked down) and made the look 2.5x slower than on foot.
	 */
	inline FLookOffset ComposeMouseLookDelta(float TurnAxisValue, float LookUpAxisValue, float Sensitivity, float YawScale, float PitchScale)
	{
		auto San = [](float V) { return FMath::IsFinite(V) ? V : 0.0f; };
		FLookOffset Out;
		Out.YawDeg = San(TurnAxisValue) * San(Sensitivity) * San(YawScale);
		Out.PitchDeg = San(LookUpAxisValue) * San(Sensitivity) * San(PitchScale);
		return Out;
	}

	/** View on sitting down: seat forward, level (pitch 0), no roll. */
	inline FRotator ResolveSitView(float SeatWorldYawDeg)
	{
		return FRotator(SitPitchDeg, NormalizeYawDeg(SeatWorldYawDeg), 0.0f);
	}

	/** View on standing up: keep the horizontal look direction (seat yaw + look yaw offset), level the pitch. */
	inline FRotator ResolveStandView(float SeatWorldYawDeg, FLookOffset Offset)
	{
		return FRotator(StandPitchDeg, NormalizeYawDeg(SeatWorldYawDeg + Offset.YawDeg), 0.0f);
	}

	/** View on standing up when the relative state was already dropped: keep the control yaw, level the pitch. */
	inline FRotator ResolveStandViewFromControl(const FRotator& ControlRot)
	{
		return FRotator(StandPitchDeg, NormalizeYawDeg(ControlRot.Yaw), 0.0f);
	}

	// ==================================================================================== K pilot-panel toggle
	enum class EPilotPanelKeyAction : uint8
	{
		None,
		Open,
		Close,
	};

	/** Inputs for the K toggle state machine (pure snapshot of the local player + UI state). */
	struct FPilotPanelKeyContext
	{
		bool bSeated = false;            // local player is seated in a pilot seat
		bool bKeyPressed = false;        // K just pressed this frame
		bool bDead = false;              // dead / spawn select owns the screen
		bool bPilotPanelOpen = false;    // pilot control panel currently open
		bool bChatInputOpen = false;     // chat input / any text entry owns the keyboard
		bool bPausedMenuVisible = false; // pause menu
		bool bMainMenuVisible = false;   // main menu
		bool bSpawnSelectOpen = false;   // death / spawn select screen
		bool bInventoryOpen = false;     // inventory modal
		bool bControlPanelOpen = false;  // structure control panel modal
		bool bBasePanelOpen = false;     // base panel modal
		bool bTextInputFocused = false;  // any other text field with keyboard focus
	};

	/**
	 * K toggle rules while seated:
	 *  - not seated / K not pressed / dead -> nothing;
	 *  - chat input, text entry, pause, main menu, spawn select -> nothing (they own the keyboard);
	 *  - pilot panel open -> Close (toggle);
	 *  - pilot panel closed + another gameplay modal open (inventory / control panel / base panel) -> nothing;
	 *  - otherwise -> Open.
	 * Driving input does not depend on this state (WASD is polled raw and works with the panel open or closed).
	 */
	inline EPilotPanelKeyAction ResolvePilotPanelKey(const FPilotPanelKeyContext& Ctx)
	{
		if (!Ctx.bSeated || !Ctx.bKeyPressed || Ctx.bDead)
		{
			return EPilotPanelKeyAction::None;
		}
		if (Ctx.bChatInputOpen || Ctx.bTextInputFocused || Ctx.bPausedMenuVisible || Ctx.bMainMenuVisible || Ctx.bSpawnSelectOpen)
		{
			return EPilotPanelKeyAction::None;
		}
		if (Ctx.bPilotPanelOpen)
		{
			return EPilotPanelKeyAction::Close;
		}
		if (Ctx.bInventoryOpen || Ctx.bControlPanelOpen || Ctx.bBasePanelOpen)
		{
			return EPilotPanelKeyAction::None;
		}
		return EPilotPanelKeyAction::Open;
	}

	// ==================================================================================== vehicle parts (input layer)
	enum class EVehiclePartFamily : uint8
	{
		Other,
		Wheel,
		Track,
	};

	/** Both wheel and track blocks make a piloted structure drivable (same predicate as ExoVeh::IsVehicleFamily). */
	inline bool IsVehiclePartFamily(EVehiclePartFamily Family)
	{
		return Family == EVehiclePartFamily::Wheel || Family == EVehiclePartFamily::Track;
	}

	/** One block sampled for the vehicle-part scan. */
	struct FVehiclePartProbe
	{
		EVehiclePartFamily Family = EVehiclePartFamily::Other;
		bool bComplete = false;
	};

	/** True when at least one block is a COMPLETE wheel or track block. Plain seats / incomplete parts are rejected. */
	inline bool HasCompleteVehicleParts(const TArray<FVehiclePartProbe>& Parts)
	{
		for (const FVehiclePartProbe& Part : Parts)
		{
			if (Part.bComplete && IsVehiclePartFamily(Part.Family))
			{
				return true;
			}
		}
		return false;
	}

	// ==================================================================================== driving input combine
	/** Raw WASD / arrows / Space state while seated. */
	struct FDriveKeys
	{
		bool bFwd = false;
		bool bBack = false;
		bool bLeft = false;
		bool bRight = false;
		bool bBrake = false;
	};

	/** VehicleInput payload derived from the keys. Steer +1 = left, -1 = right (server integrates wheel steer + track pivot). */
	struct FDriveInput
	{
		float Throttle = 0.0f;
		float Steer = 0.0f;
		float Brake = 0.0f;

		bool IsNeutral() const { return Throttle == 0.0f && Steer == 0.0f && Brake == 0.0f; }
		bool operator==(const FDriveInput& Other) const
		{
			return Throttle == Other.Throttle && Steer == Other.Steer && Brake == Other.Brake;
		}
		bool operator!=(const FDriveInput& Other) const { return !(*this == Other); }
	};

	/**
	 * W/S -> throttle +1 / -1 (opposite keys cancel to 0), A/D -> steer +1 (left) / -1 (right) (opposite cancel to 0),
	 * Space -> brake 1. Same semantics for wheel and track vehicles: the input layer sends one tuple per structure.
	 */
	inline FDriveInput CombineDriveInput(const FDriveKeys& Keys)
	{
		FDriveInput Out;
		Out.Throttle = (Keys.bFwd && !Keys.bBack) ? 1.0f : ((Keys.bBack && !Keys.bFwd) ? -1.0f : 0.0f);
		Out.Steer = (Keys.bLeft && !Keys.bRight) ? 1.0f : ((Keys.bRight && !Keys.bLeft) ? -1.0f : 0.0f);
		Out.Brake = Keys.bBrake ? 1.0f : 0.0f;
		return Out;
	}

	/** Tuple sent when leaving the seat / UI capture / death: everything neutral. */
	inline FDriveInput NeutralDriveInput()
	{
		return FDriveInput();
	}

	// ==================================================================================== self-tests
	inline void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bCond, const TCHAR* Label)
		{
			(bCond ? OutPass : OutFail).Add(FString(Label));
		};
		auto Near = [](float A, float B, float Tol = 0.01f) { return FMath::Abs(A - B) <= Tol; };
		auto NearYaw = [&Near](float A, float B, float Tol = 0.01f) { return FMath::Abs(NormalizeYawDeg(A - B)) <= Tol; };

		// 1) seat forward from the seat block LocalRot for 0 / 90 / 180 / 270 deg (+X of the seat mesh = look direction).
		{
			struct FSeatCase { float LocalYaw; float ExpectYaw; };
			const FSeatCase Cases[] = {
				{ 0.0f, 0.0f }, { 90.0f, 90.0f }, { 180.0f, 180.0f }, { 270.0f, -90.0f },
			};
			bool bOk = true;
			for (const FSeatCase& Case : Cases)
			{
				const FQuat Rot(FVector::UpVector, FMath::DegreesToRadians(Case.LocalYaw));
				const FVector Fwd = Rot.RotateVector(FVector(1.0, 0.0, 0.0));
				const float Derived = ForwardYawDeg(Fwd);
				const float World = SeatWorldForwardYawDeg(0.0f, Derived);
				bOk &= NearYaw(Derived, Case.ExpectYaw, 0.05f) && NearYaw(World, Case.ExpectYaw, 0.05f) && NearYaw(Derived, Case.LocalYaw, 0.05f);
			}
			Check(bOk, TEXT("ExoSeat: seat forward yaw from seat LocalRot 0/90/180/270 deg -> 0/90/180/-90 (seat mesh +X = pilot look)"));
		}

		// 2) structure yaw + seat local yaw = world seat forward; tilted forward projects to horizontal; vertical falls back.
		{
			const float World90 = SeatWorldForwardYawDeg(90.0f, 90.0f);
			const float WorldWrap = SeatWorldForwardYawDeg(170.0f, 30.0f);
			const float Tilted = ForwardYawDeg(FVector(0.0, 1.0, 5.0));
			const float Vertical = ForwardYawDeg(FVector(0.0, 0.0, 1.0), 45.0f);
			const float SeatLocalQuat = ForwardYawDeg(FQuat(FVector::UpVector, FMath::DegreesToRadians(180.0f)).RotateVector(FVector(1.0, 0.0, 0.0)));
			Check(NearYaw(World90, 180.0f) && NearYaw(WorldWrap, -160.0f) && NearYaw(Tilted, 90.0f) && NearYaw(Vertical, 45.0f) && NearYaw(SeatLocalQuat, 180.0f),
				TEXT("ExoSeat: seat world forward = structure yaw + seat local yaw (wraps at +/-180), tilted vectors project to horizontal, vertical falls back"));
		}

		// 3) sit snap: seat forward, pitch 0, no roll.
		{
			const FRotator Sit = ResolveSitView(-135.0f);
			const FRotator SitWrap = ResolveSitView(270.0f);
			Check(NearYaw(Sit.Yaw, -135.0f) && Near(Sit.Pitch, 0.0f) && Near(Sit.Roll, 0.0f) && NearYaw(SitWrap.Yaw, -90.0f) && Near(SitWrap.Pitch, 0.0f),
				TEXT("ExoSeat: sit snap = seat forward yaw, pitch 0, roll 0 (yaw normalized)"));
		}

		// 4) look is relative to the seat frame: compose + extract round-trip for arbitrary seat yaw / offsets.
		{
			const float SeatYaw = 40.0f;
			FLookOffset Off; Off.YawDeg = 65.0f; Off.PitchDeg = -22.0f;
			const FRotator View = ComposeSeatedView(SeatYaw, Off);
			const FLookOffset Back = ExtractLookOffset(SeatYaw, View);
			// Same relative look on a vehicle that turned by +120 deg (seat yaw 160): camera rotates with the seat frame.
			const FRotator Turned = ComposeSeatedView(160.0f, Off);
			const bool bOk = NearYaw(View.Yaw, 105.0f) && Near(View.Pitch, -22.0f) && Near(View.Roll, 0.0f)
				&& NearYaw(Back.YawDeg, 65.0f) && Near(Back.PitchDeg, -22.0f)
				&& NearYaw(Turned.Yaw, 120.0f + 105.0f) && Near(Turned.Pitch, -22.0f)
				&& NearYaw(Turned.Yaw - View.Yaw, 120.0f);
			Check(bOk, TEXT("ExoSeat: seated look = seat yaw + relative look offset (round-trip), vehicle yaw delta rotates the camera by the same delta"));
		}

		// 5) mouse look accumulates in the seat frame, pitch clamped to +/-85 deg, yaw wraps.
		{
			FLookOffset Off;
			Off = ApplyLookDelta(Off, 30.0f, 20.0f);
			const float Yaw1 = Off.YawDeg, Pitch1 = Off.PitchDeg;
			Off = ApplyLookDelta(Off, 350.0f, 500.0f); // yaw wraps to 20, pitch clamps to +85
			const float Yaw2 = Off.YawDeg, PitchHi = Off.PitchDeg;
			Off = ApplyLookDelta(Off, 0.0f, -1000.0f); // pitch clamps to -85
			const float PitchLo = Off.PitchDeg;
			const FRotator Clamped = ComposeSeatedView(0.0f, FLookOffset{ 0.0f, 200.0f });
			Check(Near(Yaw1, 30.0f) && Near(Pitch1, 20.0f) && NearYaw(Yaw2, 20.0f) && Near(PitchHi, 85.0f) && Near(PitchLo, -85.0f) && Near(Clamped.Pitch, 85.0f),
				TEXT("ExoSeat: look deltas accumulate in the seat frame, yaw wraps, pitch clamps to +/-85 deg"));
		}

		// 6) zero offset = looking straight along the current seat forward, pitch level.
		{
			const FRotator Straight = ComposeSeatedView(-170.0f, FLookOffset());
			Check(NearYaw(Straight.Yaw, -170.0f) && Near(Straight.Pitch, 0.0f) && Near(Straight.Roll, 0.0f),
				TEXT("ExoSeat: zero look offset looks along the current seat forward (level)"));
		}

		// 7) stand-up: keep the horizontal look yaw (seat yaw + look yaw offset), level the pitch.
		{
			FLookOffset Off; Off.YawDeg = 35.0f; Off.PitchDeg = -40.0f;
			const FRotator Stand = ResolveStandView(100.0f, Off);
			const FRotator StandWrap = ResolveStandView(170.0f, FLookOffset{ 40.0f, 70.0f });
			const FRotator StandFallback = ResolveStandViewFromControl(FRotator(-30.0f, 250.0f, 0.0f));
			Check(NearYaw(Stand.Yaw, 135.0f) && Near(Stand.Pitch, 0.0f) && Near(Stand.Roll, 0.0f)
				&& NearYaw(StandWrap.Yaw, -150.0f) && Near(StandWrap.Pitch, 0.0f)
				&& NearYaw(StandFallback.Yaw, -110.0f) && Near(StandFallback.Pitch, 0.0f),
				TEXT("ExoSeat: stand-up keeps the view yaw (seat yaw + look yaw), levels pitch to 0 and wraps yaw"));
		}

		// 8) K toggle seated: closed -> Open, open -> Close.
		{
			FPilotPanelKeyContext Ctx;
			Ctx.bSeated = true; Ctx.bKeyPressed = true;
			Ctx.bPilotPanelOpen = false;
			const EPilotPanelKeyAction A1 = ResolvePilotPanelKey(Ctx);
			Ctx.bPilotPanelOpen = true;
			const EPilotPanelKeyAction A2 = ResolvePilotPanelKey(Ctx);
			Check(A1 == EPilotPanelKeyAction::Open && A2 == EPilotPanelKeyAction::Close,
				TEXT("ExoSeat: K while seated toggles the pilot panel (closed -> Open, open -> Close)"));
		}

		// 9) K ignored when not seated, not pressed, or dead.
		{
			FPilotPanelKeyContext Ctx;
			Ctx.bKeyPressed = true; Ctx.bSeated = false;
			const EPilotPanelKeyAction NotSeated = ResolvePilotPanelKey(Ctx);
			Ctx.bSeated = true; Ctx.bKeyPressed = false;
			const EPilotPanelKeyAction NotPressed = ResolvePilotPanelKey(Ctx);
			Ctx.bKeyPressed = true; Ctx.bDead = true;
			const EPilotPanelKeyAction Dead = ResolvePilotPanelKey(Ctx);
			Check(NotSeated == EPilotPanelKeyAction::None && NotPressed == EPilotPanelKeyAction::None && Dead == EPilotPanelKeyAction::None,
				TEXT("ExoSeat: K does nothing when not seated / not just pressed / dead"));
		}

		// 10) K blocked by chat / text entry / pause / main menu / spawn select, and by other gameplay modals when closed.
		{
			bool bBlockedOk = true;
			auto Blocked = [](TFunctionRef<void(FPilotPanelKeyContext&)> Setup) -> bool
			{
				FPilotPanelKeyContext C; C.bSeated = true; C.bKeyPressed = true;
				Setup(C);
				return ResolvePilotPanelKey(C) == EPilotPanelKeyAction::None;
			};
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bChatInputOpen = true; });
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bTextInputFocused = true; });
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bPausedMenuVisible = true; });
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bMainMenuVisible = true; });
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bSpawnSelectOpen = true; });
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bInventoryOpen = true; });
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bControlPanelOpen = true; });
			bBlockedOk &= Blocked([](FPilotPanelKeyContext& C) { C.bBasePanelOpen = true; });
			Check(bBlockedOk, TEXT("ExoSeat: K is blocked by chat / text entry / pause / main menu / spawn select / inventory / control panel / base panel"));
		}

		// 11) vehicle part detection: complete Wheel or Track accepted; empty / incomplete / non-vehicle rejected.
		{
			TArray<FVehiclePartProbe> None;
			TArray<FVehiclePartProbe> IncompleteWheel;
			IncompleteWheel.Add({ EVehiclePartFamily::Wheel, false });
			TArray<FVehiclePartProbe> IncompleteTrack;
			IncompleteTrack.Add({ EVehiclePartFamily::Track, false });
			TArray<FVehiclePartProbe> OtherOnly;
			OtherOnly.Add({ EVehiclePartFamily::Other, true });
			TArray<FVehiclePartProbe> MixedIncompleteOther;
			MixedIncompleteOther.Add({ EVehiclePartFamily::Wheel, false });
			MixedIncompleteOther.Add({ EVehiclePartFamily::Other, true });
			TArray<FVehiclePartProbe> CompleteWheel;
			CompleteWheel.Add({ EVehiclePartFamily::Other, true });
			CompleteWheel.Add({ EVehiclePartFamily::Wheel, true });
			TArray<FVehiclePartProbe> CompleteTrack;
			CompleteTrack.Add({ EVehiclePartFamily::Other, false });
			CompleteTrack.Add({ EVehiclePartFamily::Track, true });
			TArray<FVehiclePartProbe> Both;
			Both.Add({ EVehiclePartFamily::Wheel, true });
			Both.Add({ EVehiclePartFamily::Track, true });
			const bool bOk = !HasCompleteVehicleParts(None) && !HasCompleteVehicleParts(IncompleteWheel)
				&& !HasCompleteVehicleParts(IncompleteTrack) && !HasCompleteVehicleParts(OtherOnly)
				&& !HasCompleteVehicleParts(MixedIncompleteOther)
				&& HasCompleteVehicleParts(CompleteWheel) && HasCompleteVehicleParts(CompleteTrack) && HasCompleteVehicleParts(Both)
				&& IsVehiclePartFamily(EVehiclePartFamily::Wheel) && IsVehiclePartFamily(EVehiclePartFamily::Track)
				&& !IsVehiclePartFamily(EVehiclePartFamily::Other);
			Check(bOk, TEXT("ExoSeat: vehicle-part scan accepts complete Wheel and Track blocks, rejects none / incomplete / other-family blocks"));
		}

		// 12) WASD combine: W = +1 throttle, S = -1; A = +1 steer (left), D = -1 (right); Space = brake.
		{
			FDriveKeys Fwd; Fwd.bFwd = true;
			FDriveKeys Back; Back.bBack = true;
			FDriveKeys Left; Left.bLeft = true;
			FDriveKeys Right; Right.bRight = true;
			FDriveKeys FwdLeft; FwdLeft.bFwd = true; FwdLeft.bLeft = true;
			FDriveKeys BackRightBrake; BackRightBrake.bBack = true; BackRightBrake.bRight = true; BackRightBrake.bBrake = true;
			const FDriveInput I1 = CombineDriveInput(Fwd);
			const FDriveInput I2 = CombineDriveInput(Back);
			const FDriveInput I3 = CombineDriveInput(Left);
			const FDriveInput I4 = CombineDriveInput(Right);
			const FDriveInput I5 = CombineDriveInput(FwdLeft);
			const FDriveInput I6 = CombineDriveInput(BackRightBrake);
			const bool bOk = I1 == FDriveInput{ 1.0f, 0.0f, 0.0f } && I2 == FDriveInput{ -1.0f, 0.0f, 0.0f }
				&& I3 == FDriveInput{ 0.0f, 1.0f, 0.0f } && I4 == FDriveInput{ 0.0f, -1.0f, 0.0f }
				&& I5 == FDriveInput{ 1.0f, 1.0f, 0.0f } && I6 == FDriveInput{ -1.0f, -1.0f, 1.0f };
			Check(bOk, TEXT("ExoSeat: WASD combine -> W throttle +1, S -1, A steer +1 (left), D -1 (right), Space brake 1 (same tuple for wheels and tracks)"));
		}

		// 13) opposite keys cancel; no keys / neutralization gives the zero tuple.
		{
			FDriveKeys Opp; Opp.bFwd = true; Opp.bBack = true; Opp.bLeft = true; Opp.bRight = true;
			const FDriveInput Cancel = CombineDriveInput(Opp);
			FDriveKeys CancelWithBrake; CancelWithBrake.bFwd = true; CancelWithBrake.bBack = true; CancelWithBrake.bBrake = true;
			const FDriveInput CancelBrake = CombineDriveInput(CancelWithBrake);
			const FDriveInput Empty = CombineDriveInput(FDriveKeys());
			const FDriveInput Neutral = NeutralDriveInput();
			Check(Cancel == FDriveInput{ 0.0f, 0.0f, 0.0f } && Cancel.IsNeutral() && CancelBrake == FDriveInput{ 0.0f, 0.0f, 1.0f } && Empty.IsNeutral() && Neutral.IsNeutral() && Neutral == Empty,
				TEXT("ExoSeat: opposite keys cancel throttle/steer to 0 (brake still applies); no keys and stand-up neutralization give (0,0,0)"));
		}

		// 14) Stage 6.0: seated mouse look sign matches the walking path with the legacy look scales (BaseGame.ini:
		//     InputYawScale=+2.5, InputPitchScale=-2.5, DefaultInput.ini bEnableLegacyInputScales=True, LookUp=MouseY*-1).
		//     Mouse up -> LookUp axis value -1 -> positive (up) pitch delta; mouse right -> Turn +1 -> positive (right) yaw.
		{
			const float Sens = 0.5f;
			const float YawScale = 2.5f;
			const float PitchScale = -2.5f;
			const FLookOffset MouseUp = ComposeMouseLookDelta(0.0f, -1.0f, Sens, YawScale, PitchScale);
			const FLookOffset MouseDown = ComposeMouseLookDelta(0.0f, 1.0f, Sens, YawScale, PitchScale);
			const FLookOffset MouseRight = ComposeMouseLookDelta(1.0f, 0.0f, Sens, YawScale, PitchScale);
			const FLookOffset MouseLeft = ComposeMouseLookDelta(-1.0f, 0.0f, Sens, YawScale, PitchScale);
			// On-foot deltas as applied by AddControllerYawInput / AddControllerPitchInput: Value * Sens * Scale.
			const float OnFootYawRight = 1.0f * Sens * YawScale;
			const float OnFootPitchUp = (-1.0f) * Sens * PitchScale;
			const FLookOffset UpOff = ApplyLookDelta(FLookOffset(), MouseUp.YawDeg, MouseUp.PitchDeg);
			const FRotator UpView = ComposeSeatedView(30.0f, UpOff);
			const FLookOffset RightOff = ApplyLookDelta(FLookOffset(), MouseRight.YawDeg, MouseRight.PitchDeg);
			const FRotator RightView = ComposeSeatedView(30.0f, RightOff);
			Check(Near(MouseUp.PitchDeg, OnFootPitchUp) && MouseUp.PitchDeg > 0.0f && Near(MouseDown.PitchDeg, -OnFootPitchUp)
				&& Near(MouseRight.YawDeg, OnFootYawRight) && MouseRight.YawDeg > 0.0f && Near(MouseLeft.YawDeg, -OnFootYawRight)
				&& UpView.Pitch > 0.0f && Near(UpView.Pitch, 1.25f) && NearYaw(RightView.Yaw, 30.0f + 1.25f) && Near(UpView.Roll, 0.0f),
				TEXT("ExoSeat: seated mouse look matches on-foot sign & speed (mouse up -> +pitch up, mouse right -> +yaw right, same legacy scales)"));
		}

		// 15) Stage 6.0: accumulated seated mouse pitch clamps to +/-85 deg, yaw wraps, non-finite axis values are ignored.
		{
			FLookOffset Off;
			for (int32 i = 0; i < 100; ++i)
			{
				const FLookOffset D = ComposeMouseLookDelta(0.0f, -1.0f, 1.0f, 2.5f, -2.5f);
				Off = ApplyLookDelta(Off, D.YawDeg, D.PitchDeg);
			}
			const float PitchTop = ComposeSeatedView(0.0f, Off).Pitch;
			for (int32 i = 0; i < 200; ++i)
			{
				const FLookOffset D = ComposeMouseLookDelta(1.0f, 1.0f, 1.0f, 2.5f, -2.5f);
				Off = ApplyLookDelta(Off, D.YawDeg, D.PitchDeg);
			}
			const float PitchBottom = Off.PitchDeg;
			const FLookOffset Bad = ComposeMouseLookDelta(FMath::Sqrt(-1.0f), FMath::Sqrt(-1.0f), 1.0f, 2.5f, -2.5f);
			const FRotator View = ComposeSeatedView(10.0f, Off, 85.0f);
			Check(Near(PitchTop, 85.0f) && Near(PitchBottom, -85.0f) && Near(View.Roll, 0.0f)
				&& Near(Bad.YawDeg, 0.0f) && Near(Bad.PitchDeg, 0.0f),
				TEXT("ExoSeat: accumulated seated mouse look clamps pitch to +/-85 deg, keeps roll 0, ignores non-finite axis values"));
		}
	}
}
