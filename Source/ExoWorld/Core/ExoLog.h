#pragma once

#include "CoreMinimal.h"

DECLARE_LOG_CATEGORY_EXTERN(LogExoWorld, Log, All);
DECLARE_LOG_CATEGORY_EXTERN(LogExoGen, Log, All);
DECLARE_LOG_CATEGORY_EXTERN(LogExoVoxel, Log, All);
DECLARE_LOG_CATEGORY_EXTERN(LogExoGeo, Log, All);
DECLARE_LOG_CATEGORY_EXTERN(LogExoMining, Log, All);
DECLARE_LOG_CATEGORY_EXTERN(LogExoNet, Log, All);
DECLARE_LOG_CATEGORY_EXTERN(LogExoSave, Log, All);
DECLARE_LOG_CATEGORY_EXTERN(LogExoRender, Log, All);

/**
 * Stage 5.5 streaming diagnostics switch: true when cvar Exo.Stream.Log is 1 (live) or -ExoStreamLog is on the
 * command line. Gates the throttled streaming / gate / slow-frame logs of the chunk, vegetation, tree and rock
 * streaming code (all under LogExoWorld).
 */
EXOWORLD_API bool ExoStreamLogEnabled();
