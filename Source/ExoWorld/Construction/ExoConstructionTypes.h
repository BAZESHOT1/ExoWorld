// ExoWorld Stage 5 — Engineering construction / power / industry shared data model (contract).
// Owned by integrator: all Stage 5 agents code against these types; additive changes only.
#pragma once

#include "CoreMinimal.h"
#include "Stage4/ExoStage4Types.h"
#include "Construction/ExoVehicleTypes.h"
#include "Construction/ExoJoints.h"
#include "ExoConstructionTypes.generated.h"

// ------------------------------------------------------------------------------------------------ enums
UENUM()
enum class EExoBuildAlign : uint8 { Surface = 0, World = 1, Structure = 2, Free = 3 };

UENUM()
enum class EExoBlockFamily : uint8
{
	Block = 0, Wall, Floor, Ceiling, Corner, Stairs, Slope, Frame,
	Pipe, Container, Battery, Solar, Refiner, Assembler,
	AssemblerAdvanced, // Stage 5.2: crafts normal + rare components
	WindTurbine,       // Stage 5.2: wind generator (output from wind + height, animated rotor)
	BasePanel,         // Stage 5.2: base control panel block (opens base overview / crafting / access / respawn)
	PilotSeat,         // Stage 5.4: pilot seat block (sit down with F, opens the base/pilot panel; mobile bases, rovers, robots)
	Wheel,             // Stage 5.6: suspension + wheel (1x1 / 3x3 / 5x5 blocks; drivable, animated)
	Track,             // Stage 5.6: caterpillar unit (1x5 / 2x9 / 3x16 blocks; drivable, animated)
	Glass,             // Stage 5.8: translucent glass construction blocks (glass_block, glass_wall; own M_Con_Glass mesh material, no shadow)
	Light,             // Stage 5.8 (Agent LIGHTS): mains-powered light blocks (lamp 60 W point light, spotlight 400 W spot light); dim proportionally to supplied power
	HydroTurbine,      // Stage 5.8 (Agent POWER-GEN): big-grid-only hydro generator (hydro_generator 5x3x3 m); output from water head between opposite faces + river current
	// Stage 6.0 (Agent MECH-JOINTS / BLOCK-GEN): construction variants + mechanism blocks (appended; keep order stable)
	Plate,             // flat plate panels (wall/floor/deck plates)
	Door,              // hinged door (toggle open/close)
	GarageDoor,        // sectional garage door (toggle open/close)
	Window,            // window / glazing panel
	Rotor,             // mechanism: rotor (spins the lighter side of the structure)
	Piston,            // mechanism: piston (extends by a given length at a given speed)
	Hinge              // mechanism: hinge (rotates the lighter side +-90 deg about a configurable axis; optional steering actuator)
};

/** Stage 5.3: build-menu categories by block role (replaces the old material-based Wood/Stone/Functional/Metal split). */
UENUM()
enum class EExoBlockCategory : uint8
{
	Construction = 0, // Строительные блоки: блоки, стены, полы, потолки, углы, ступени, склоны, каркасы (дерево/камень/железо)
	Storage = 1,      // Хранение: контейнеры, конвейеры и соединительные трубы (порты соединения)
	Production = 2,   // Производство: очиститель, сборщик, продвинутый сборщик
	Energy = 3,       // Энергия: солнечная панель, аккумуляторы, ветрогенератор
	Control = 4,      // Управление: панель управления базой и будущие кресла пилота / консоли
	Movement = 5      // Движение (Stage 5.6): колёса с подвеской и гусеницы
};

UENUM()
enum class EExoBatteryMode : uint8 { Auto = 0, ChargeOnly = 1, DischargeOnly = 2 };

UENUM()
enum class EExoMachineState : uint8 { Off = 0, Idle, Working, NoPower, NoInput, OutputFull, Blocked };

UENUM()
enum class EExoItemFilter : uint8 { All = 0, Ores, Ingots, Components, Tools, Misc };

UENUM()
enum class EExoConRequestType : uint8
{
	PlaceBlock = 1,     // FExoBuildComponent -> server: place a frame at a world transform (fields: Key=BlockDefId, GridId=snap mode (0/1), Loc, Rot(yaw/pitch/roll) or Quat parts, TargetGrid, ParentCell)
	UpgradeBlock = 2,   // mallet hit on a block: A=StructureId, B=BlockIndex, C=Hardness hint (server validates cost/range)
	RemoveBlock = 3,    // A=StructureId, B=BlockIndex
	ToggleBlock = 4,    // A=StructureId, B=BlockIndex (enabled on/off)
	SetBatteryMode = 5, // A=StructureId, B=BlockIndex, C=mode
	SetFilter = 6,      // A=StructureId, B=BlockIndex, C=filter
	SetBlockFilter = 7, // A=StructureId, B=BlockIndex, C=filter value
	QueueRecipe = 8,    // A=StructureId, B=BlockIndex, Key=RecipeId, C=count
	CancelQueue = 9,    // A=StructureId, B=BlockIndex, C=queue index (-1 = clear)
	PrioritizeQueue = 10, // A=StructureId, B=BlockIndex, C=queue index, IntD=delta (-1/+1)
	MoveItem = 11,      // inventory transfer: A=StructureId, B=BlockIndex, IntA=fromInv (0 input/container,1 output,2 player), IntB=fromSlot, IntC=toInv, IntD=toSlot, IntE=count (<=0 all), Key=ItemId hint
	SetAccess = 12,     // A=StructureId, C=mode (0 private, 1 public use, 2 public build)
	ClaimStructure = 13, // A=StructureId
	SetPlayerAccess = 14, // A=StructureId, B=PlayerId, C=flags (1 = use blocks, 2 = build/destroy blocks & terrain within 50 m), D=allow (1/0)
	SetRespawnPoint = 15, // A=StructureId, B=1 add / 0 remove respawn point (server computes safe ground at the structure)
	AdjustQueue = 16,     // A=StructureId, B=BlockIndex (-1 = auto: any capable assembler in the structure), Key=RecipeId, C=delta (positive queue more, negative remove up to |C|)
	MoveItemBetween = 17, // base transfer between two blocks of one structure: A=StructureId, B=FromBlock, C=FromInv, D=FromSlot, E=ToBlock, F=ToInv, G=ToSlot, FloatA=count (<=0 whole stack)
	RequestPlayerList = 18, // server answers with Client_ReceivePlayerList (online players for the base access page)
	SitSeat = 19,         // Stage 5.4 pilot seat: A=StructureId, B=BlockIndex, C=1 sit down / 0 stand up (server validates access/reach)
	SetVehicleSettings = 20, // Stage 5.6: A=StructureId, B=BlockIndex, C=EExoVehicleField, FloatA=value (server validates block/field/access)
	VehicleInput = 21,    // Stage 5.6 driving: A=StructureId, FloatA=throttle (-1..1), FloatB=steer (-1..1), FloatC=brake (0..1); server requires seated driver
	SetJointField = 22    // Stage 6.0 mechanisms: A=StructureId, B=BlockIndex, C=EExoJointField, FloatA=value (server validates joint block / field / use access, clamps)
};

UENUM()
enum class EExoConEventType : uint8
{
	StructureCreated = 1,   // full snapshot follows via fields / items
	StructureRemoved = 2,
	StructureSync = 3,      // whole structure snapshot (small arrays in Items/Ids/Ints)
	BlockChanged = 4,       // A=StructureId, B=BlockIndex: block state updated (Progress/Enabled/stage/inventories)
	BlockRemoved = 5,
	PowerSync = 6,          // A=StructureId: Power fields synced via FloatA..F, Int arrays
	MachineSync = 7,        // A=StructureId, B=BlockIndex: machine state + inventories
	StructureMerged = 8,    // A=old, B=new (snapshot)
	ItemMoved = 9,          // sync of inventories (A=StructureId, B=BlockIndex; Items)
	StructureMotionSync = 12, // Stage 5.4 dynamic structure transform (GridId=StructureId, IntA=GridKind, VecA=OriginCm, RotA=Rotation, FloatA..D=linear velocity + angular speed for client extrapolation)
	VehicleSync = 13      // Stage 5.6 vehicle telemetry/animation: GridId=StructureId, IntA=unit count, IntB=seat block, FloatA..D=throttle/steer/brake/speed km/h, Floats=ExoVeh::FloatsPerUnit per unit
};

// ------------------------------------------------------------------------------------------------ definitions
struct FExoPortDef
{
	FIntVector CellOffset = FIntVector::ZeroValue; // in 25 cm cells relative to block min corner
	FIntVector Dir = FIntVector(1, 0, 0);          // face direction (local structure axes)
	EExoItemFilter Filter = EExoItemFilter::All;
	bool bInput = true;
	bool bOutput = true;
};

/** Static definition of a placeable block (built by ExoBlocks registry, Agent BLOCKS). All sizes in 25 cm cells. */
struct FExoBlockDef
{
	FName Id;
	FString NameRu;
	FString NameEn;
	FString DescRu;
	FString DescEn;
	EExoBlockCategory Category = EExoBlockCategory::Construction;
	EExoBlockFamily Family = EExoBlockFamily::Block;
	/**
	 * Occupancy footprint in structure cells (each cell = 1 m on a Big-grid structure, 0.25 m on a Small-grid structure).
	 * Construction blocks/walls/stairs/slopes/frames/pipes: (1,1,1) on both grids (1 m vs 0.25 m cubes).
	 * Functional blocks keep physical sizes: battery_large big (1,1,1) / small (4,4,4) = 1 m cube both;
	 * battery_small big (1,1,1) / small (1,1,2) = 0.25x0.25x0.5 m on small grid (mesh 0.25x0.25x0.5 inside the 1 m cell on big);
	 * solar_panel big (2,1,1) / small (8,4,1) = 2x1 m, mesh 0.25 m thick; refiner/assembler big (2,1,1) / small (8,4,4) = 2x1x1 m;
	 * container big (1,1,1) / small (4,4,4) = 1 m cube; conveyor big (1,1,1) / small (1,1,1) = 1 m / 0.25 m pipe segment.
	 */
	FIntVector SizeCellsBig = FIntVector(1, 1, 1);
	FIntVector SizeCellsSmall = FIntVector(1, 1, 1);
	/** Stage 5.8: block can only be placed on the Big (1 m) grid; Small-grid placement is rejected (hydro_generator). */
	bool bBigGridOnly = false;
	/** Total material cost for a 1 m-grid structure (complete block). */
	TArray<FExoCraftIngredient> CostBig;
	/** Total material cost for a 0.25 m-grid structure (complete block). */
	TArray<FExoCraftIngredient> CostSmall;
	/** Game content paths for the 3 visual stages (complete mesh, grey partial material, frame ghost material, HUD icon). */
	FString MeshCompletePath;
	FString PartialMaterialPath;
	FString FrameMaterialPath;
	FName IconId;
	FLinearColor Tint = FLinearColor::White;
	// Functional capabilities
	bool bFunctional = false;
	bool bConductive = true;      // completed blocks always conduct power (all construction blocks included)
	bool bStoresItems = false;    // exposes inventories (container, machines)
	bool bIsPipe = false;         // conveyor tube
	bool bGeneratesPower = false; // solar panel
	bool bConsumesPower = false;  // refiner/assembler
	bool bStoresPower = false;    // battery
	float PowerPeakW = 0.0f;      // solar peak W (at 100% illumination)
	float PowerUseW = 0.0f;       // nominal consumption W when working
	float PowerCapWh = 0.0f;      // battery capacity Wh
	float MaxChargeW = 0.0f;      // battery charge limit W
	float MaxDischargeW = 0.0f;   // battery discharge limit W
	int32 InputSlots = 0;         // machine input / container storage slots (containers: InputSlots = capacity, OutputSlots = 0)
	int32 OutputSlots = 0;
	TArray<FExoPortDef> Ports;    // item ports (local cells/directions)
	/** Default item filter for containers. */
	EExoItemFilter DefaultFilter = EExoItemFilter::All;
	/** Wind turbine rotor (Stage 5.2): separate spinning mesh path, hub offset from the block min corner (block local cm at mesh scale 1) and spin axis (block local, unit). */
	FString RotorMeshPath;
	FVector RotorOffsetCm = FVector::ZeroVector;
	FVector RotorAxis = FVector(1.0, 0.0, 0.0);
	/** Rotor angular speed at rated output (rad/s); 0 = no rotor. */
	float RotorMaxRadPerSec = 0.0f;
	/** Stage 5.4: block dry mass kg (0 = auto from occupied bbox volume and material density fallback) — included in structure weight. */
	float MassKg = 0.0f;
	/** Stage 5.4: displacement volume cm^3 when fully submerged (0 = auto from occupied bbox volume). Buoyancy uses per-block volume and centre of mass. */
	float BuoyancyVolumeCm3 = 0.0f;
	// ---- Stage 5.6 vehicle parts (wheels / tracks). None for normal building blocks.
	EExoVehiclePart VehiclePart = EExoVehiclePart::None;
	/** Wheel: diameter in big-grid blocks (1 / 3 / 5). Track: length in big-grid blocks (5 / 9 / 16). Physical size is the same on both grids. */
	int32 VehicleSizeBlocks = 1;
	/** Track: width in big-grid blocks (1 / 2 / 3). Wheel: 1. */
	int32 VehicleWidthBlocks = 1;
	/** Static mount/housing mesh used by AExoStructureActor ISM for vehicle parts (full assembly in MeshCompletePath is for previews). */
	FString VehicleMountMeshPath;
};

/** Crafting machine recipe (ExoIndustry registry). */
struct FExoMachineRecipe
{
	FName Id;
	FString NameRu;
	FString NameEn;
	FName Machine = TEXT("refiner"); // "refiner" or "assembler"
	FName InputItem;
	int32 InputCount = 1;
	/** Additional ingredients beyond InputItem/InputCount (multi-ingredient assembler recipes).
	 *  Use ExoIndustry::GetRecipeIngredients(Recipe, Out) to read the complete ingredient list. */
	TArray<FExoCraftIngredient> ExtraInputs;
	FName OutputItem;
	int32 OutputCount = 1;
	float TimeSeconds = 4.0f;
	float PowerW = 25.0f;
};

struct FExoQueueItem
{
	FName RecipeId;
	int32 Count = 0;
};

// ------------------------------------------------------------------------------------------------ runtime state
/** One placed block inside a structure. Cell = min corner in 25 cm cells of the structure lattice (may be negative). */
struct FExoBlockInstance
{
	int32 Index = 0;                 // index inside FExoStructure::Blocks (stable while structure lives)
	FName DefId;
	FIntVector Cell = FIntVector::ZeroValue;
	/** Rotation of the mesh relative to the structure lattice axes (yaw/pitch/roll multiples of 45°, free for the first block is baked into structure axes). */
	FQuat LocalRot = FQuat::Identity;
	/** 0..100 build progress; 0 = frame/ghost, 1..99 = partially built (grey), 100 = complete. */
	uint8 Progress = 0;
	bool bEnabled = true;
	// power / battery
	EExoBatteryMode BatteryMode = EExoBatteryMode::Auto;
	float ChargeWh = 0.0f;
	// runtime power snapshot (server, replicated via events)
	float OutPowerW = 0.0f;    // current generation (solar)
	float InPowerW = 0.0f;     // current consumption (machines)
	float ChargeW = 0.0f;      // current battery charging power (+)
	float DischargeW = 0.0f;   // current battery discharging power (+)
	/** Set by ExoPower::TickStructure: true when this consumer got the power it requested this tick. */
	bool bPowered = false;
	/** Set by ExoIndustrySim::TickStructure: true when the machine wants to work (drives power demand). */
	bool bRequestPower = false;
	/** Power (W) requested by the active recipe while bRequestPower is true (informational for UI; power sim may use Def.PowerUseW). */
	float RequestedPowerW = 0.0f;
	// machine
	EExoMachineState MachineState = EExoMachineState::Off;
	FName CurrentRecipe;
	float ProgressSeconds = 0.0f;
	float ProgressTotal = 0.0f;
	TArray<FExoItemStack> InputItems;   // size = Def.InputSlots (containers: storage)
	TArray<FExoItemStack> OutputItems;  // size = Def.OutputSlots (machines)
	TArray<FExoQueueItem> Queue;        // assembler production queue
	EExoItemFilter Filter = EExoItemFilter::All; // container filter
	/** Cached power-graph component id (recomputed on structure change). */
	int32 PowerComponent = -1;
	// ---- Stage 5.6 vehicle parts: per-block settings (persisted/replicated in snapshot) + runtime telemetry
	FExoVehicleSettings Vehicle;
	FExoVehicleBlockState VehicleState;
	// ---- Stage 6.0 mechanisms (rotor / piston / hinge): per-block settings + runtime state (persisted / replicated; defaults
	// for non-joint blocks; the derived fields bFlip / bHasHead / masses are refreshed by ExoJoints::TickStructure)
	FExoJointSettings Joint;
	FExoJointState JointState;

	bool IsComplete() const { return Progress >= 100; }
};

/** Universal structure / grid entity. Local coordinate system: OriginCm + Axes (unit vectors). */
struct FExoStructure
{
	int32 Id = 0;
	int32 OwnerPlayerId = 0;
	/** Access mode: 0 private, 1 public use (interact), 2 public build. */
	uint8 AccessMode = 1;
	/** World transform of the lattice cell (0,0,0) corner and local axes: X = forward, Y = right, Z = up of the structure. */
	FVector OriginCm = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	/** 0 = Big grid (1 m snapping), 1 = Small grid (0.25 m snapping). */
	uint8 GridKind = 0;
	TArray<FExoBlockInstance> Blocks;
	/** Occupancy: every occupied 25 cm cell -> Block index. */
	TMap<FIntVector, int32> CellToBlock;
	// Aggregated power snapshot (server, synced for UI)
	float TotalGenW = 0.0f;
	float TotalUseW = 0.0f;
	float TotalChargeW = 0.0f;
	float TotalDischargeW = 0.0f;
	float StoredWh = 0.0f;
	float CapacityWh = 0.0f;
	float BalanceW = 0.0f;
	uint32 Version = 0;
	uint8 bDirtyPower : 1;
	// ---- Stage 5.4: dynamic structures (not connected to the ground) — weight & buoyancy physics
	bool bDynamic = false;               // true = no block touches the ground/world (simulated: gravity + buoyancy)
	bool bGrounded = true;               // true = at least one block rests on terrain/world (static structure)
	float BlockMassKg = 0.0f;            // sum of block masses (Def.MassKg / auto)
	float InventoryMassKg = 0.0f;        // sum of items in all storage blocks (item MassKg * count)
	float TotalMassKg = 0.0f;            // BlockMassKg + InventoryMassKg
	FVector CenterOfMassLocalCm = FVector::ZeroVector; // structure-local cm (mass-weighted: blocks + inventory contents at their block centre)
	float BuoyancyVolumeCm3 = 0.0f;      // total displacement volume of all blocks (full submersion)
	float SubmergedVolumeCm3 = 0.0f;     // currently submerged displacement volume (from the water surface per block)
	float SubmergedFraction = 0.0f;      // SubmergedVolumeCm3 / max(1, BuoyancyVolumeCm3), 0..1
	float BuoyancyForceN = 0.0f;         // rho(1000 kg/m^3) * g * V_sub
	float GravityForceN = 0.0f;          // TotalMassKg * g
	float NetForceN = 0.0f;              // BuoyancyForceN - GravityForceN (+N up)
	FVector LinearVelocity = FVector::ZeroVector; // cm/s world (dynamic structures)
	FVector AngularVelocity = FVector::ZeroVector; // deg/s world pitch/yaw/roll rates (dynamic structures)
	// ---- Stage 5.8 rigid-body dynamics transient caches (never serialized; rebuilt by ExoDyn::RecomputeMassProperties)
	FMatrix InertiaBodyKgM2 = FMatrix(ForceInit);        // body-space 3x3 inertia about the CoM, rows/cols = local X,Y,Z (kg*m^2)
	FMatrix InverseInertiaBodyKgM2 = FMatrix(ForceInit); // inverse of InertiaBodyKgM2 (kg^-1*m^-2); world Iinv = R * Iinv_body * R^T
	bool bInertiaValid = false;                           // false after load/import -> the physics step recomputes mass properties
	float DynamicsRestTimeSec = 0.0f;                     // continuous time spent touching terrain below the rest speed thresholds (s)
	float WaterplaneAreaCm2 = 0.0f;                       // effective waterplane area of the blocks cut by the water surface (cm^2, from ComputeBuoyancy)
	// ---- Stage 5.6 vehicle state (wheels / tracks, authority simulation; summary replicated for UI)
	FExoVehicleState Vehicle;
	// Stage 5.2: respawn point + per-player permissions (owner always has full access)
	bool bHasRespawnPoint = false;
	FVector RespawnLocationCm = FVector::ZeroVector;
	TArray<int32> AllowedUsePlayers;   // player ids granted "use blocks"
	TArray<int32> AllowedBuildPlayers; // player ids granted "build/destroy blocks & terrain within 50 m"
	// helpers implemented in ExoStructure.cpp (Agent 1)
	FVector CellToLocalCm(const FIntVector& Cell) const;      // cell min corner -> local cm (25 cm units)
	FVector CellToWorldCm(const FIntVector& Cell) const;
	FTransform CellToWorldTransform(const FIntVector& Cell, const FQuat& LocalBlockRot = FQuat::Identity) const;
	bool WorldToCell(const FVector& WorldCm, const FQuat& LocalBlockRot, FIntVector& OutCell) const;
	bool IsCellFree(const FIntVector& MinCell, const FIntVector& SizeCells, int32 IgnoreBlock = -1) const;
	void Occupy(const FExoBlockInstance& B, const FIntVector& SizeCells);
	void Vacate(const FExoBlockInstance& B, const FIntVector& SizeCells);
	int32 FindBlockAtCell(const FIntVector& Cell) const;
	FBox GetBoundsWorld() const;
};

// ------------------------------------------------------------------------------------------------ RPC payloads (USTRUCT for replication)
USTRUCT()
struct FExoConRequest
{
	GENERATED_BODY()
	UPROPERTY() uint8 Type = 0;
	UPROPERTY() int32 A = 0;
	UPROPERTY() int32 B = 0;
	UPROPERTY() int32 C = 0;
	UPROPERTY() int32 D = 0;
	UPROPERTY() int32 E = 0;
	UPROPERTY() int32 F = 0;
	UPROPERTY() int32 G = 0;
	UPROPERTY() FName Key;
	UPROPERTY() FVector Loc = FVector::ZeroVector;
	UPROPERTY() FRotator Rot = FRotator::ZeroRotator;
	UPROPERTY() int32 GridKind = 0;
	UPROPERTY() int32 AlignMode = 0;
	UPROPERTY() float FloatA = 0.0f;
	UPROPERTY() float FloatB = 0.0f; // Stage 5.6 VehicleInput: steer (-1..1, + = left)
	UPROPERTY() float FloatC = 0.0f; // Stage 5.6 VehicleInput: brake (0..1)
};

USTRUCT()
struct FExoConEvent
{
	GENERATED_BODY()
	UPROPERTY() uint8 Type = 0;
	UPROPERTY() int32 GridId = 0;
	UPROPERTY() int32 BlockIndex = 0;
	UPROPERTY() int32 IntA = 0;
	UPROPERTY() int32 IntB = 0;
	UPROPERTY() int32 IntC = 0;
	UPROPERTY() int32 IntD = 0;
	UPROPERTY() FName Key;
	UPROPERTY() FVector VecA = FVector::ZeroVector;
	UPROPERTY() FRotator RotA = FRotator::ZeroRotator;
	UPROPERTY() float FloatA = 0.0f;
	UPROPERTY() float FloatB = 0.0f;
	UPROPERTY() float FloatC = 0.0f;
	UPROPERTY() float FloatD = 0.0f;
	UPROPERTY() TArray<FExoItemStack> Items;
	UPROPERTY() TArray<float> Floats; // Stage 5.6 VehicleSync: ExoVeh::FloatsPerUnit per vehicle unit, in CollectVehicleUnitBlocks order
	UPROPERTY() FString Blob; // serialized snapshot for full sync (optional, JSON)
};
