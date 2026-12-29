// ExoWorld Stage 4 — interaction prompt query + F-key execution (pickups, drinking water, block upgrades).
// HUD calls ExoInteraction::Compute each frame to draw the [F] prompt; AExoPlayerController binds the F key to
// ExoInteraction::Execute. Implemented by Agent CORE (Stage4/ExoInteraction.cpp).
#pragma once

#include "CoreMinimal.h"
#include "Stage4/ExoStage4Types.h"

class AExoPlayerController;

namespace ExoInteraction
{
	/**
	 * Computes the F-key interaction under the player's crosshair:
	 *  - completed functional placed block within 330 cm -> UseBlock (control panel), Stage 5
	 *  - small loose rock within ~260 cm (UExoLooseRockSubsystem aim cone) -> PickRock, Stage 5.1
	 *  - item pickup within 320 cm (aim-assisted: nearest pickup within 6 degrees of the view ray)
	 *  - stick pile / felled tree log (Black Alder), Stage 4 trees
	 *  - drinking water when looking at water within 280 cm (crosshair hit) or standing in water below eye level
	 *  - incomplete placed building block (stage < 2) within 330 cm while tool_mallet is the item in hand
	 *    (selected hotbar stack) -> UpgradeBlock hint [ЛКМ] "Построить" with "ПКМ разобрать" in the subtitle
	 *    (Progress01 = block build progress 0..1 for the HUD progress bar)
	 *  - complete non-functional placed block while tool_mallet is in hand -> UpgradeBlock hint [ПКМ] "Разобрать"
	 *    / "Dismantle" (Progress01 = 1.0, no bar); complete functional blocks keep UseBlock [F] with the dismantle
	 *    hint appended. F never executes UpgradeBlock (LMB/RMB mallet actions are handled by AExoPlayerCharacter).
	 * Returns bValid = false when nothing F-interactable is targeted.
	 */
	EXOWORLD_API FExoInteractionInfo Compute(AExoPlayerController* PC);

	/** Executes the F-key interaction computed above (routes through the server-authoritative requests).
	 *  Stage 5.6: reads LeftShift/RightShift at the moment of the press — plain F picks ONE item/log/stick,
	 *  Shift+F takes the whole stack / all remaining logs / the whole stick pile. */
	EXOWORLD_API bool Execute(AExoPlayerController* PC);

	/** Explicit variant (QA / demo): bAll = true forces the Shift+F take-all path, bAll = false forces single pickup. */
	EXOWORLD_API bool Execute(AExoPlayerController* PC, bool bAll);
}
