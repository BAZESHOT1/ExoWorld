// ExoWorld UI — Stage 5.9 vehicle tuning panel (Agent VEH-UI): the «Движение» / "Movement" tab (tab 4) of the base /
// pilot panel. Self-contained state + layout + painting + input for the whole tab; SExoBasePanel only forwards calls.
//
// Structure (top -> bottom, inside the panel content rect, all sizes in scale units S):
//   1. Header / status card (fixed): vehicle class + unit counts, speed + direction (D/N/R), mass, contacts,
//      throttle/steer/brake input bars, power now/avg/peak/est. max/supply, power bar and warning chips
//      («Нет энергии», «Не хватает N Вт», «Низкий заряд», «Нет опоры», «Перевёрнут»).
//   2. Unit selector card (fixed): «ДВИЖИТЕЛИ» caption + driving key legend + unit chips «Все» / К1..Кn / Г1..Гn
//      (dot = contact / slip), wraps to as many rows as needed.
//   3. Scroll view (wheel / scrollbar):
//        a. Quick card: presets («Стандарт», «Быстрый», «Внедорожник», «Маневренный» for wheels, «Тягач» for tracks)
//           + 4 global quick sliders per unit kind (max speed, power, grip/pressure, steering) that edit ALL units of
//           the kind at once.
//        b. Unit card: either the "all units" telemetry table (when chip «Все» is selected) or the selected unit's
//           header (name, size, position/role badges, live telemetry) + field rows grouped into sections
//           «Ходовая» / «Привод» / «Руление» / «Дополнительно»; rows are generated generically from
//           EExoVehicleField::Count + ExoVeh::IsFieldApplicable/FieldRange/FieldLabel/FormatFieldValue, so fields added
//           to the backend enum appear automatically (unknown ids land in «Дополнительно»).
//      Slider rows: label + one-line hint on the left, value + reset button + [−] slider [+] on the right;
//      drag with LMB anywhere on the control band (keeps tracking outside the row), Shift = fine step (1/5),
//      mouse wheel over the band = one step, double-click = reset to the block default (ExoVeh::ApplyDefaultSettings).
//      Discrete rows: label + hint + pill chips + reset button.
//
// All edits are sent through the existing server-authoritative SetVehicleSettings request (A=StructureId, B=Block,
// C=Field, FloatA=Value) via UExoConstructionSubsystem::SendRequest, with per (block, field) duplicate suppression and
// an ~12 Hz throttle for drags (trailing value flushed from Tick and on mouse-up).
#pragma once

#include "CoreMinimal.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"
#include "Construction/ExoVehicleTypes.h"
#include "Construction/ExoJoints.h"
#include "UI/ExoStructure3DView.h"

class UExoUISubsystem;
class AExoPlayerController;
class UExoConstructionSubsystem;
struct FExoStructure;
struct FExoBlockDef;

namespace ExoVehPanel
{
	// ------------------------------------------------------------------------------------------------ geometry
	struct FRect
	{
		float X = 0.f, Y = 0.f, W = 0.f, H = 0.f;
		FRect() {}
		FRect(float InX, float InY, float InW, float InH) : X(InX), Y(InY), W(InW), H(InH) {}
		float R() const { return X + W; }
		float B() const { return Y + H; }
		FVector2D Center() const { return FVector2D(X + W * 0.5f, Y + H * 0.5f); }
		bool Contains(const FVector2D& P) const { return P.X >= X && P.X < X + W && P.Y >= Y && P.Y < Y + H; }
	};

	// ------------------------------------------------------------------------------------------------ enums / data
	enum class EPreset : uint8
	{
		Standard = 0, // defaults for every unit (ExoVeh::ApplyDefaultSettings)
		Fast,         // speed + power + firmer/lower suspension
		Offroad,      // clearance + soft springs + grip
		Agile,        // wheels only: steering angle + agile chassis
		Tank,         // tracks only: steering strength + pivot + grip
		Count
	};

	enum class EFieldSection : uint8
	{
		Chassis = 0, // Stiffness, Nonlinearity, RideHeight, TirePressure, Grip
		Drive,       // MaxSpeedKmh, DrivePowerKW, DriveMode
		Steering,    // SteerMode, MaxSteerDeg, TrackSteerStrength, TrackPivotSteer, TrackSteerMode
		Extra,       // every unknown / future field id (appended by VEH-CORE)
		Count
	};

	enum class EInputResult : uint8
	{
		None = 0,
		Handled,
		Capture, // widget must call CaptureMouse
		Release  // widget must release mouse capture
	};

	struct FFieldValue
	{
		EExoVehicleField Field = EExoVehicleField::Stiffness;
		float Value = 0.f;
	};

	// ------------------------------------------------------------------------------------------------ pure helpers
	/** True when the field is a discrete mode (ExoVeh::FieldRange step >= 1 and an integer range <= 3.5, e.g. 0..3 chips or 0..1 toggle). */
	bool IsDiscreteField(EExoVehicleField Field, int32& OutMaxIndex);
	/** ExoVeh::FieldRange with a safe fallback (0..1 step 0.05) if the backend reports an empty range for a new field. */
	void GetFieldRange(EExoVehicleField Field, float& OutMin, float& OutMax, float& OutStep);
	/** Clamps Raw to the field range and snaps it to the field grid (or a 1/5 fine grid when bFine). Discrete fields round to an integer. */
	float SnapFieldValue(EExoVehicleField Field, float Raw, bool bFine = false);
	/** Section a field belongs to; unknown ids go to EFieldSection::Extra. */
	EFieldSection SectionOfField(EExoVehicleField Field);
	/** ExoVeh::FieldLabel with fallbacks (other language, then "Параметр #id"). */
	FString FieldLabelSafe(EExoVehicleField Field);
	/** Short one-line description shown under the field label. */
	FString FieldHint(EExoVehicleField Field);
	/** ExoVeh::FormatFieldValue with a numeric fallback for fields the backend has not formatted yet. */
	FString FormatFieldSafe(EExoVehicleField Field, const FExoVehicleSettings& Settings);
	/** Chip caption for a discrete value (formatted through ExoVeh::FormatFieldValue on a temp settings struct). */
	FString ChipLabel(EExoVehicleField Field, int32 Value);
	/** Short label used by the global quick sliders. */
	FString QuickFieldLabel(EExoVehicleField Field);

	/** 1 = wheels, 2 = tracks, 3 = both. */
	int32 PresetTargetMask(EPreset Preset);
	FString PresetLabel(EPreset Preset);
	/**
	 * Builds the preset bundle for one block: starts from ExoVeh::ApplyDefaultSettings(Def) and applies the preset
	 * overrides (clamped + snapped through the field enum helpers, only for fields applicable to Part). For Standard
	 * every applicable field is emitted with its default value; other presets emit only the changed fields.
	 * Returns the number of emitted values; returns 0 if the preset does not target this part. OutTarget (optional)
	 * receives the full resulting settings struct.
	 */
	int32 BuildPreset(EPreset Preset, EExoVehiclePart Part, const FExoBlockDef& Def, TArray<FFieldValue>& OutValues, FExoVehicleSettings* OutTarget = nullptr);

	// ------------------------------------------------------------------------------------------------ Stage 6.0: joints
	/** Localized kind name: Ротор / Поршень / Шарнир. */
	FString JointKindLabel(ExoJoints::EExoJointKind Kind);
	/** ExoJoints::FieldLabel with RU/EN fallback and a final "Параметр #id" fallback. */
	FString JointFieldLabelSafe(ExoJoints::EExoJointField Field);
	/** One-line hint under a joint field label. */
	FString JointFieldHint(ExoJoints::EExoJointField Field, ExoJoints::EExoJointKind Kind);
	/** ExoJoints::FieldRange with a safe fallback (0..1 step 0.05) when the backend returns an empty range. */
	void GetJointFieldRange(ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field, float& OutMin, float& OutMax, float& OutStep);
	/** Reads / writes a field of FExoJointSettings through the field enum (single point of contact with the struct layout). */
	float JointGetField(const ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field);
	void JointSetField(ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field, float Value);
	/** Clamps Raw to the field range, snaps to the step (1/5 when bFine) or rounds discrete fields, then lets ExoJoints::ClampField apply cross-field limits. */
	float SnapJointValue(ExoJoints::EExoJointKind Kind, const ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field, float Raw, bool bFine = false);
	/** ExoJoints::FormatValue with a numeric fallback. */
	FString FormatJointField(ExoJoints::EExoJointKind Kind, const ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field);
	/** Caption of a discrete joint chip: custom labels for Mode / Axis / SteerActuator, ExoJoints::FormatValue otherwise. */
	FString JointChipLabel(ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field, int32 Value);
	/** Editable fields of a joint kind in display order. */
	void GetJointFields(ExoJoints::EExoJointKind Kind, TArray<ExoJoints::EExoJointField>& OutFields);
	/** Double-click / reset target: the kind's default value for Field. */
	float JointFieldDefault(ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field);
	/** "yes/no" chip value for SteerActuator (1/0). */
	inline constexpr int32 HingeSteerActuatorFieldValue(bool bOn) { return bOn ? 1 : 0; }

	/** Throttled sender for RequestSetJointField (dedup per (block, field), ~12 Hz trailing flush). */
	struct FJointSender
	{
		struct FEntry { int32 Block = INDEX_NONE; ExoJoints::EExoJointField Field = ExoJoints::EExoJointField::Mode; float Value = 0.f; double Time = -100.0; };
		TArray<FEntry> LastSent;
		TArray<FEntry> Pending;
		void Reset() { LastSent.Reset(); Pending.Reset(); }
		void Send(UExoUISubsystem* UI, AExoPlayerController* PC, UExoConstructionSubsystem* Con, int32 StructureId, ExoJoints::EExoJointKind Kind, int32 Block, ExoJoints::EExoJointField Field, float Value, bool bThrottle);
		void Flush(UExoUISubsystem* UI, AExoPlayerController* PC, UExoConstructionSubsystem* Con, int32 StructureId);
	};

	/** Pure-helper self checks (presets, snapping, discrete detection, sections, fallbacks, Stage 6.0 3D-view + joint/steering helpers). Returns the number of checks; appends failure descriptions. */
	int32 RunSelfTests(TArray<FString>& OutFailures);

	// ------------------------------------------------------------------------------------------------ panel widget logic
	class FVehiclePanel
	{
	public:
		FVehiclePanel();

		/** Binds the UI subsystem / controller / construction subsystem used to send SetVehicleSettings requests. */
		void SetContext(UExoUISubsystem* InUI, AExoPlayerController* InPC, UExoConstructionSubsystem* InCon);
		/** Resets selection/scroll/drag when the panel is (re)opened. */
		void OnPanelOpened();
		/** Cancels an active drag/scrollbar drag (tab switch, key shortcut); pending throttled values are kept. */
		void CancelDrag();
		bool IsCapturing() const { return bDragActive || bScrollDrag || bOrbitActive || bJDragActive; }
		/** Flushes throttled drag values once their send window elapsed (call every Tick while tab 4 is active). */
		void Tick(const FExoStructure& Struct);
		/** Rebuilds the whole tab layout (selection validation, scroll clamping, hit rects). Call from ComputeLayout. */
		void BuildLayout(const FExoStructure& Struct, const FRect& Content, float InScale, bool bInPilot);
		/** Paints the tab (status card, selector, scroll view, scrollbar). */
		void Paint(FSlateWindowElementList& Out, int32 BaseLayer, const FGeometry& Geo, const FExoStructure& Struct, const FVector2D& MousePos, bool bMouseInside) const;

		EInputResult OnMouseDown(const FExoStructure& Struct, const FVector2D& P, bool bShift);
		EInputResult OnMouseUp(const FExoStructure& Struct, const FVector2D& P);
		bool OnMouseMove(const FExoStructure& Struct, const FVector2D& P, bool bShift);
		/** Mouse wheel: over a slider band = one step; elsewhere inside the scroll view = scroll. Returns true when handled. */
		bool OnMouseWheel(const FExoStructure& Struct, const FVector2D& P, float WheelDelta, bool bShift);

		// --- introspection for QA / logs ---
		int32 GetSelectedBlock() const { return SelectedBlock; }
		float GetScroll() const { return Scroll; }
		const TArray<int32>& GetUnits() const { return L.Units; }

	private:
		// ---- layout visual records (rebuilt by BuildLayout) ----
		struct FSliderVis
		{
			FRect Row;      // whole row / cell
			FRect Hit;      // pressable band of the slider (line 2, steppers excluded)
			FRect Track;    // visual track
			FRect Minus;    // − stepper
			FRect Plus;     // + stepper
			float ValueRight = 0.f;   // right edge for the formatted value (quick cells)
			int32 Block = INDEX_NONE; // >= 0: single-unit slider; INDEX_NONE: quick slider (KindMask)
			uint8 KindMask = 0;       // quick slider target: 1 wheels, 2 tracks
			bool bQuick = false;
			bool bMixed = false;      // quick slider: units of the kind currently differ
			EExoVehicleField Field = EExoVehicleField::Stiffness;
			float Min = 0.f, Max = 1.f, Step = 0.05f;
			float CurValue = 0.f, DefaultValue = 0.f;
			bool bModified = false;   // CurValue differs from DefaultValue
			FExoVehicleSettings Base; // live settings template (first unit of the kind) for value formatting previews
		};

		/** One field row of the selected unit: label/hint column geometry (left) + control column origin (right). */
		struct FRowVis
		{
			FRect Row;
			float LabelMaxW = 0.f;
			float CtrlX = 0.f;
			float RowCY = 0.f;
			bool bDiscrete = false;
			EExoVehicleField Field = EExoVehicleField::Stiffness;
		};

		struct FChipVis
		{
			FRect Rect;
			int32 Block = INDEX_NONE;
			EExoVehicleField Field = EExoVehicleField::DriveMode;
			int32 Value = 0;
			bool bActive = false;
		};

		struct FResetVis
		{
			FRect Rect;
			int32 Block = INDEX_NONE;
			uint8 KindMask = 0;
			bool bQuick = false;
			EExoVehicleField Field = EExoVehicleField::Stiffness;
			bool bEnabled = false; // value differs from default
		};

		struct FPresetBtnVis
		{
			FRect Rect;
			EPreset Preset = EPreset::Standard;
			bool bApplied = false;
		};

		struct FUnitChipVis
		{
			FRect Rect;
			int32 Block = INDEX_NONE; // INDEX_NONE = «Все»
			int32 UnitIdx = INDEX_NONE;
			int32 Kind = 0;           // 0 = all, 1 = wheel, 2 = track
			int32 Ordinal = 0;        // К1 / Г1 ... (1-based)
			FString Label;
		};

		struct FTableRowVis
		{
			FRect Rect;
			int32 Block = INDEX_NONE;
		};

		struct FSectionCaption
		{
			FRect Rect;
			EFieldSection Section = EFieldSection::Chassis;
		};

		// Stage 6.0: records of the joint quick card under the 3D view (left column, fixed / not scrolled).
		struct FJointSliderVis
		{
			FRect Row, Hit, Track, Minus, Plus;
			float ValueRight = 0.f;
			int32 Block = INDEX_NONE;
			ExoJoints::EExoJointField Field = ExoJoints::EExoJointField::Mode;
			float Min = 0.f, Max = 1.f, Step = 0.05f;
			float CurValue = 0.f, DefaultValue = 0.f;
			bool bModified = false;
		};

		struct FJointChipVis
		{
			FRect Rect;
			int32 Block = INDEX_NONE;
			ExoJoints::EExoJointField Field = ExoJoints::EExoJointField::Mode;
			int32 Value = 0;
			bool bActive = false;
		};

		struct FJointBtnVis
		{
			FRect Rect;
			int32 Block = INDEX_NONE;
			int32 Action = 0; // 1 piston extend, 2 piston retract, 3 piston stop, 4 rotor stop, 5 reset joint field to default
			ExoJoints::EExoJointField Field = ExoJoints::EExoJointField::Mode;
			bool bEnabled = true;
		};

		struct FLayout
		{
			float Scale = 1.f;
			bool bPilot = false;
			bool bBuilt = false;
			FRect Content, StatusCard, SelectorCard, View, UnitCard, QuickCard;
			float Scroll = 0.f, MaxScroll = 0.f, ContentH = 0.f;
			int32 Selected = INDEX_NONE;
			bool bHasUnits = false;
			bool bShowAll = false;
			int32 NumWheels = 0, NumTracks = 0;
			TArray<int32> Units;
			TArray<FUnitChipVis> Chips;
			TArray<FPresetBtnVis> Presets;
			TArray<FSliderVis> Sliders;
			TArray<FRowVis> Rows;
			TArray<FChipVis> ChipsField;
			TArray<FResetVis> Resets;
			TArray<FSectionCaption> Captions;
			TArray<FTableRowVis> TableRows;
			float TableHeaderY = 0.f;
			float TableRowH = 0.f, TableRowStride = 0.f;
			float UnitHeaderH = 0.f;
			float NoteY = 0.f;
			TArray<FString> NoteLines;

			// ---- Stage 6.0: 3D projection column (left of the parameter column) + selected joint quick card
			FRect LeftCol, RightCol, Card3D, Canvas3D, ResetViewBtn, SteerStrip, SteerBtn, QuickCard3D;
			TArray<FJointSliderVis> JSliders;   // joint quick-card sliders (left column, not scrolled)
			TArray<FJointChipVis> JChips;       // joint quick-card discrete chips (Mode / Axis / SteerActuator)
			TArray<FJointBtnVis> JBtns;         // joint quick-card action buttons (piston extend/retract/stop, rotor stop)
			TArray<FChipVis> WheelSteerChips;   // selected wheel quick card: SteerMode chips
			int32 SelectedJoint = INDEX_NONE;
			int32 ActuatorBlock = INDEX_NONE;
			int32 NumSteeringWheels = 0;
			bool bCanDisableWheelSteer = false;
		};

		struct FSendEntry
		{
			int32 Block = INDEX_NONE;
			EExoVehicleField Field = EExoVehicleField::Stiffness;
			float Value = 0.f;
			double Time = -100.0;
		};

		// ---- Stage 6.0: 3D view + joint quick card ----
		void Build3DLayout(const FExoStructure& S);
		void SendJoint(int32 Block, ExoJoints::EExoJointField Field, float Value, bool bThrottle);
		void StepJointSlider(const FExoStructure& S, const FJointSliderVis& Sl, int32 Dir, bool bFine);
		void BeginJointDrag(const FJointSliderVis& Sl);
		void ApplyJointDragAt(const FExoStructure& S, const FVector2D& P, bool bThrottle, bool bFine);
		bool IsJointFieldDragging(const FJointSliderVis& Sl, float& OutValue) const;
		void JointAction(const FExoStructure& S, const FJointBtnVis& Btn);
		void DisableAllWheelSteering(const FExoStructure& S);
		void SelectFrom3DClick(const FExoStructure& S, const FVector2D& P);
		void Paint3DCard(FSlateWindowElementList& Out, int32 L0, const FGeometry& Geo, const FExoStructure& S, const FVector2D& MP, bool bIn) const;

		// ---- send path ----
		int32 StructureId() const;
		void SendValue(int32 Block, EExoVehicleField Field, float Value, bool bThrottle);
		void FlushPendingDue();
		const FSendEntry* FindLastSent(int32 Block, EExoVehicleField Field) const;

		// ---- actions ----
		void ApplyPreset(const FExoStructure& Struct, EPreset Preset);
		void ResetFieldToDefault(const FExoStructure& Struct, int32 Block, uint8 KindMask, EExoVehicleField Field);
		void StepSlider(const FExoStructure& Struct, const FSliderVis& Sl, int32 Dir, bool bFine);
		void SelectUnit(int32 Block, int32 UnitIdx);
		void BeginDrag(const FSliderVis& Sl);
		void ApplyDragAt(const FExoStructure& S, const FVector2D& P, bool bThrottle, bool bFine);
		void SetScrollFromBar(float Y);
		bool IsFieldDragging(const FSliderVis& Sl, float& OutValue) const;

		// ---- helpers ----
		static float DefaultOfField(const FExoStructure& S, int32 Block, EExoVehicleField Field);
		static void ComputeRole(const FExoStructure& S, const TArray<int32>& Units, int32 Block, FString& OutPosition, FString& OutRole, int32& OutAxle, int32& OutSide);
		void ComputePresetApplied(const FExoStructure& S, FPresetBtnVis& Btn) const;

	private:
		TWeakObjectPtr<UExoUISubsystem> UI;
		TWeakObjectPtr<AExoPlayerController> PC;
		TWeakObjectPtr<UExoConstructionSubsystem> Con;

		mutable FLayout L;

		// selection: -3 = not chosen yet (auto -> first unit on next layout), -1 = «Все», >= 0 = block index
		int32 SelectedBlock = -3;
		float Scroll = 0.f;

		// slider drag
		bool bDragActive = false;
		int32 DragBlock = INDEX_NONE;
		uint8 DragKindMask = 0;
		EExoVehicleField DragField = EExoVehicleField::Stiffness;
		float DragTrackX = 0.f, DragTrackW = 1.f, DragMin = 0.f, DragMax = 1.f, DragValue = 0.f;
		// scrollbar drag
		bool bScrollDrag = false;
		float ScrollDragOffset = 0.f;

		// double-click detection (reset to default)
		double LastClickTime = -10.0;
		int32 LastClickBlock = INDEX_NONE;
		uint8 LastClickMask = 0;
		EExoVehicleField LastClickField = EExoVehicleField::Stiffness;

		// request dedup + throttled drag values
		TArray<FSendEntry> LastSent;
		TArray<FSendEntry> Pending;

		// ---- Stage 6.0: 3D view camera / drag state / joint quick card ----
		ExoView3D::FCamera Cam3D;
		mutable ExoView3D::FScene Scene3D;
		int32 SelectedJoint = INDEX_NONE;
		bool bOrbitActive = false;      // LMB held on the 3D canvas
		bool bOrbitMoved = false;       // moved > threshold: rotating (mouse-up does not select)
		FVector2D OrbitPressPos = FVector2D::ZeroVector;
		FVector2D OrbitLastPos = FVector2D::ZeroVector;
		bool bJDragActive = false;
		int32 JDragBlock = INDEX_NONE;
		ExoJoints::EExoJointField JDragField = ExoJoints::EExoJointField::Mode;
		float JDragTrackX = 0.f, JDragTrackW = 1.f, JDragMin = 0.f, JDragMax = 1.f, JDragValue = 0.f;
		double JLastClickTime = -10.0;
		int32 JLastClickBlock = INDEX_NONE;
		ExoJoints::EExoJointField JLastClickField = ExoJoints::EExoJointField::Mode;
		FJointSender JSender;
		// Stage 6.0 fix: paint diagnostics (one log line per scene-key/0.25 s: faces, verts, resource handle)
		mutable uint32 LastLogged3DKey = 0;
		mutable int32 LastLogged3DFaces = -1;
		mutable double Last3DLogTime = -10.0;
	};
}

// ====================================================================================================================
// Stage 6.0: «Механизмы» / "Mechanisms" tab (tab 5) — list of all rotor / piston / hinge blocks of the viewed structure
// grouped by kind, each with live state (angle, speed, extension, moving side) and editable ExoJoints fields.
// ====================================================================================================================
namespace ExoMechPanel
{
	struct FMechRowVis
	{
		ExoVehPanel::FRect Rect;
		int32 Block = INDEX_NONE;
		ExoJoints::EExoJointKind Kind = ExoJoints::EExoJointKind::None;
		ExoJoints::EExoJointField Field = ExoJoints::EExoJointField::Mode;
		float LabelMaxW = 0.f, CtrlX = 0.f, RowCY = 0.f;
		bool bDiscrete = false;
		bool bActionRow = false; // label-only caption for the piston / rotor action buttons row
	};

	struct FMechSliderVis
	{
		ExoVehPanel::FRect Row, Hit, Track, Minus, Plus, Reset;
		bool bResetEnabled = false;
		float ValueRight = 0.f;
		int32 Block = INDEX_NONE;
		ExoJoints::EExoJointKind Kind = ExoJoints::EExoJointKind::None;
		ExoJoints::EExoJointField Field = ExoJoints::EExoJointField::Mode;
		float Min = 0.f, Max = 1.f, Step = 0.05f;
		float CurValue = 0.f, DefaultValue = 0.f;
		bool bModified = false;
	};

	struct FMechChipVis
	{
		ExoVehPanel::FRect Rect;
		int32 Block = INDEX_NONE;
		ExoJoints::EExoJointField Field = ExoJoints::EExoJointField::Mode;
		int32 Value = 0;
		bool bActive = false;
	};

	struct FMechBtnVis
	{
		ExoVehPanel::FRect Rect;
		int32 Block = INDEX_NONE;
		int32 Action = 0; // 1 piston extend, 2 piston retract, 3 piston stop, 4 rotor stop
		bool bEnabled = true;
		bool bPrimary = false;
	};

	struct FMechCardVis
	{
		ExoVehPanel::FRect Rect;
		ExoVehPanel::FRect HintRect;
		int32 Block = INDEX_NONE;
		ExoJoints::EExoJointKind Kind = ExoJoints::EExoJointKind::None;
		FString Title;
	};

	class FMechPanel
	{
	public:
		void SetContext(UExoUISubsystem* InUI, AExoPlayerController* InPC, UExoConstructionSubsystem* InCon);
		void OnPanelOpened();
		void CancelDrag();
		bool IsCapturing() const { return bDragActive || bScrollDrag || bOrbitActive; }
		void Tick(const FExoStructure& Struct);
		void BuildLayout(const FExoStructure& Struct, const ExoVehPanel::FRect& Content, float InScale);
		void Paint(FSlateWindowElementList& Out, int32 BaseLayer, const FGeometry& Geo, const FExoStructure& Struct, const FVector2D& MousePos, bool bMouseInside) const;
		ExoVehPanel::EInputResult OnMouseDown(const FExoStructure& Struct, const FVector2D& P, bool bShift);
		ExoVehPanel::EInputResult OnMouseUp(const FExoStructure& Struct, const FVector2D& P);
		bool OnMouseMove(const FExoStructure& Struct, const FVector2D& P, bool bShift);
		bool OnMouseWheel(const FExoStructure& Struct, const FVector2D& P, float WheelDelta, bool bShift);

	private:
		struct FLayout
		{
			float Scale = 1.f;
			bool bBuilt = false;
			bool bHasJoints = false;
			ExoVehPanel::FRect Content, View;
			// Stage 6.0 fix: 3D projection column (left) next to the mechanism cards (right)
			ExoVehPanel::FRect Card3D, Canvas3D, ResetViewBtn;
			int32 SelectedJoint = INDEX_NONE;
			float Scroll = 0.f, MaxScroll = 0.f, ContentH = 0.f;
			int32 NumRotors = 0, NumPistons = 0, NumHinges = 0;
			TArray<FMechCardVis> Cards;
			TArray<FMechRowVis> Rows;
			TArray<FMechSliderVis> Sliders;
			TArray<FMechChipVis> Chips;
			TArray<FMechBtnVis> Btns;
		};
		int32 StructureId() const;
		void SelectFrom3DClick(const FExoStructure& S, const FVector2D& P);
		void SendJoint(int32 Block, ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field, float Value, bool bThrottle);
		void StepSlider(const FExoStructure& S, const FMechSliderVis& Sl, int32 Dir, bool bFine);
		void BeginDrag(const FMechSliderVis& Sl);
		void ApplyDragAt(const FExoStructure& S, const FVector2D& P, bool bThrottle, bool bFine);
		bool IsSliderDragging(const FMechSliderVis& Sl, float& OutValue) const;
		void DoAction(const FExoStructure& S, const FMechBtnVis& Btn);
		void SetScrollFromBar(float Y);
		void FlushPending();

		TWeakObjectPtr<UExoUISubsystem> UI;
		TWeakObjectPtr<AExoPlayerController> PC;
		TWeakObjectPtr<UExoConstructionSubsystem> Con;
		mutable FLayout L;
		float Scroll = 0.f;
		bool bDragActive = false;
		int32 DragBlock = INDEX_NONE;
		ExoJoints::EExoJointField DragField = ExoJoints::EExoJointField::Mode;
		float DragTrackX = 0.f, DragTrackW = 1.f, DragMin = 0.f, DragMax = 1.f, DragValue = 0.f;
		bool bScrollDrag = false;
		float ScrollDragOffset = 0.f;
		double LastClickTime = -10.0;
		int32 LastClickBlock = INDEX_NONE;
		ExoJoints::EExoJointField LastClickField = ExoJoints::EExoJointField::Mode;
		ExoVehPanel::FJointSender Sender;
		// Stage 6.0 fix: 3D camera / orbit drag / scene cache / one-time paint diagnostics
		ExoView3D::FCamera Cam3D;
		mutable ExoView3D::FScene Scene3D;
		int32 SelectedJoint = INDEX_NONE;
		bool bOrbitActive = false;
		bool bOrbitMoved = false;
		FVector2D OrbitPressPos = FVector2D::ZeroVector;
		FVector2D OrbitLastPos = FVector2D::ZeroVector;
		mutable uint32 LastLogged3DKey = 0;
		mutable double Last3DLogTime = -10.0;
	};
}
