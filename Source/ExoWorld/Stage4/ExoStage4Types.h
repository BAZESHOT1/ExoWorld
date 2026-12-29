// ExoWorld Stage 4 — shared gameplay/UI data types (items, recipes, building blocks, chat, interaction).
// Owned by: integrator (contract). Do not change field names/semantics without updating UI + CORE agents.
#pragma once

#include "CoreMinimal.h"
#include "ExoStage4Types.generated.h"

/** Item category used by the inventory filter chips (Все / Ресурсы / Руды / Компоненты / Инструменты / Прочее). */
UENUM(BlueprintType)
enum class EExoItemCategory : uint8
{
	Resource = 0,   // soil, sand, stone, wood, plant fiber...
	Ore = 1,        // iron/copper/gold/silver/uranium/cobalt/philonite ore
	Component = 2,  // planks, sticks, ingots, nails, frames...
	Tool = 3,       // tools (axe / pickaxe / build mallet ...)
	Misc = 4
};

UENUM(BlueprintType)
enum class EExoBuildCategory : uint8
{
	Wood = 0,   // Деревянные блоки
	Stone = 1,  // Каменные блоки
	Frame = 2   // Каркасные блоки
};

UENUM(BlueprintType)
enum class EExoChatChannel : uint8
{
	Global = 0, // Общий чат сервера
	Local = 1,  // Локальный чат (радиус LocalRangeCm)
	Team = 2,   // Командный чат
	Direct = 3  // Личные сообщения
};

/** Static definition of an item (see ExoItemRegistry). IconId selects the procedural icon in ExoUI. */
USTRUCT(BlueprintType)
struct FExoItemDef
{
	GENERATED_BODY()

	FName Id;
	FString Name;
	FString Description;
	EExoItemCategory Category = EExoItemCategory::Misc;
	float MassKg = 0.5f;
	int32 MaxStack = 99;
	FName IconId;
	FLinearColor Tint = FLinearColor::White;
	/** Tool tier (0 for non-tools). */
	int32 Tier = 0;
	/** Stage 5.1/5.2: first-person held world model path (e.g. /Game/Components/Meshes/SM_Comp_gear.SM_Comp_gear); empty = generic tinted fallback. */
	FString WorldMeshPath;
};

/** One inventory / hotbar stack. ItemId.IsNone() or Count <= 0 means empty. */
USTRUCT(BlueprintType)
struct FExoItemStack
{
	GENERATED_BODY()

	UPROPERTY()
	FName ItemId;

	UPROPERTY()
	int32 Count = 0;

	bool IsEmpty() const { return Count <= 0 || ItemId.IsNone(); }
	void Clear() { ItemId = NAME_None; Count = 0; }
};

USTRUCT(BlueprintType)
struct FExoCraftIngredient
{
	GENERATED_BODY()

	UPROPERTY()
	FName ItemId;

	UPROPERTY()
	int32 Count = 1;
};

/** Crafting recipe (see ExoItems::Recipes()). */
USTRUCT(BlueprintType)
struct FExoCraftRecipe
{
	GENERATED_BODY()

	FName Id;
	/** Grouping label shown in the recipe list ("Материалы", "Инструменты", ...). */
	FString Category;
	FName ResultItemId;
	int32 ResultCount = 1;
	TArray<FExoCraftIngredient> Ingredients;
	FString Description;
};

/** Placeable building block definition (see ExoBuilding::Blocks()). */
USTRUCT(BlueprintType)
struct FExoBuildBlockDef
{
	GENERATED_BODY()

	FName Id;
	FString Name;
	FString Description;
	EExoBuildCategory Category = EExoBuildCategory::Wood;
	/** Cube edge length in cm (100 = 1 m block, 50 / 25 = smaller blocks). */
	float SizeCm = 100.0f;
	FName IconId;
	/** Material cost deducted from the inventory when the block is placed (server-authoritative). */
	TArray<FExoCraftIngredient> Cost;
	FLinearColor Tint = FLinearColor(0.55f, 0.38f, 0.22f);
};

/** Chat message replicated from the server (see UExoChatComponent). */
USTRUCT(BlueprintType)
struct FExoChatMessage
{
	GENERATED_BODY()

	UPROPERTY()
	FString SenderName;

	/** Unique player id (APlayerState::GetPlayerId) — disambiguates players with identical display names. */
	UPROPERTY()
	int32 SenderId = 0;

	UPROPERTY()
	EExoChatChannel Channel = EExoChatChannel::Global;

	UPROPERTY()
	FString Text;

	/** Server world time seconds at which the server accepted the message. */
	UPROPERTY()
	float TimeSeconds = 0.0f;

	/** Distance (cm) from the local viewer to the sender for Local channel messages (0 otherwise). */
	UPROPERTY()
	float DistanceCm = 0.0f;

	/** True for server-generated notices (no player sender). */
	UPROPERTY()
	bool bSystem = false;
};

/** What the local player is currently aiming at (HUD prompt + F-key interaction). */
UENUM(BlueprintType)
enum class EExoInteractKind : uint8
{
	None = 0,
	Pickup = 1,       // [F] Подобрать — предмет на земле
	Drink = 2,        // [F] Выпить — вода
	UpgradeBlock = 3, // [F] Построить — каркас/блок под киянку (стадия 0→1→2)
	ChopTree = 4,     // [ЛКМ] Срубить — дерево (показывает HUD)
	MineTerrain = 5,  // [ЛКМ] Добыть — руда/порода (показывает HUD)
	HarvestLog = 6,   // [F] Добыть брёвна — сваленное бревно (Black Alder, Agent ALDER)
	UseBlock = 7,     // [F] Управление — завершённый функциональный блок (Stage 5 control panel)
	PickRock = 8,     // [F] Подобрать — лежащий небольшой камень (Stage 5.1; TargetId = rock id)
	SitSeat = 9       // [F] Сесть — кресло пилота (Stage 5.4; StructureId/BlockIndex)
};

struct FExoInteractionInfo
{
	bool bValid = false;
	EExoInteractKind Kind = EExoInteractKind::None;
	/** Key label shown in the prompt badge: "F" (interaction) or "ЛКМ" (left mouse). */
	FString KeyLabel;
	/** Action verb: "Подобрать", "Выпить", "Построить", "Срубить", "Добыть". */
	FString Action;
	/** Target object name: "Камень", "Железная руда", "Вода", "Деревянный блок", "Ель"... */
	FString Target;
	/** Optional extra line (e.g. block stage or tool hint). */
	FString SubTarget;
	/** World-space location of the target (used by Execute for validation/closest lookup). */
	FVector WorldLocation = FVector::ZeroVector;
	/** Optional action payload (pickup actor for Pickup, block actor for UpgradeBlock, stick pile for Pickup). */
	TWeakObjectPtr<AActor> Actor;
	/** Optional numeric payload (tree id for HarvestLog). Appended by Agent ALDER (Stage 4 trees). */
	uint64 TargetId = 0;
	/** Stage 5 construction block payload (UseBlock / UpgradeBlock): structure id and block index. */
	int32 StructureId = 0;
	int32 BlockIndex = -1;
	/** Build progress 0..1 of the aimed placed block (UpgradeBlock prompts; HUD progress bar). */
	float Progress01 = 0.0f;
};
