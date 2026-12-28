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
	 *  - item pickup within 320 cm (aim-assisted: nearest pickup within 6 degrees of the view ray)
	 *  - drinking water when looking at water within 280 cm (crosshair hit) or standing in water below eye level
	 *  - upgrading a placed building block (stage < 2) within 320 cm
	 * Returns bValid = false when nothing F-interactable is targeted.
	 */
	EXOWORLD_API FExoInteractionInfo Compute(AExoPlayerController* PC);

	/** Executes the F-key interaction computed above (routes through the server-authoritative requests). */
	EXOWORLD_API bool Execute(AExoPlayerController* PC);
}
