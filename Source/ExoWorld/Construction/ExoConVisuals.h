// ExoWorld Stage 5 — shared visual helpers for construction blocks (mesh scale rule + asset lookup fallbacks) (Agent GRID).
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

class UStaticMesh;
class UMaterialInterface;
struct FExoBlockDef;

namespace ExoConVisuals
{
	/** Engine fallback cube (1 m, pivot at center) + its basic material. */
	EXOWORLD_API UStaticMesh* GetFallbackCubeMesh();
	EXOWORLD_API UMaterialInterface* GetFallbackMaterial();

	/** Default material asset paths when a block definition leaves them empty. */
	extern const TCHAR* const FrameMaterialAssetPath;   // /Game/Construction/Materials/M_Con_FrameGhost
	extern const TCHAR* const PartialMaterialAssetPath; // /Game/Construction/Materials/M_Con_GreyClay
	extern const TCHAR* const DefaultMeshAssetPath;     // /Engine/BasicShapes/Cube
	extern const TCHAR* const DefaultMaterialAssetPath; // /Engine/BasicShapes/BasicShapeMaterial

	/**
	 * Construction pieces (Block, Wall, Floor, Ceiling, Corner, Stairs, Slope, Frame, Pipe) are authored inside a
	 * 1 m cube cell -> scaled by CellCm(GridKind) / 100. Functional devices (Container, Battery, Solar, Refiner,
	 * Assembler) are authored at physical size in metres with the min corner at the origin -> scale 1.
	 */
	EXOWORLD_API float MeshScaleForDef(const FExoBlockDef& Def, int32 GridKind);
	EXOWORLD_API bool IsConstructionFamily(EExoBlockFamily Family);

	/** Resolves "/Game/Foo/Bar" or "/Game/Foo/Bar.Bar" into an object path usable by LoadObject. */
	EXOWORLD_API FString ResolveAssetPath(const FString& Path);

	/** Loads a mesh/material asset; returns nullptr when the path is empty or the asset is missing (quiet). */
	EXOWORLD_API UStaticMesh* LoadMeshAsset(const FString& Path);
	EXOWORLD_API UMaterialInterface* LoadMaterialAsset(const FString& Path);
}
