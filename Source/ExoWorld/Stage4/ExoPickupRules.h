// ExoWorld Stage 5.6 (Agent PICKUP-FIX) — pure manual-pickup modifier rules.
// F (no Shift) picks exactly ONE item / log / stick from the targeted stack; Shift+F (LeftShift or RightShift held at
// the moment of the press) takes the WHOLE stack / all remaining logs / the whole stick pile. Auto-pickup keeps taking
// the whole pickup stack (it calls Pickup_Server with the default bAll = true).
#pragma once

#include "CoreMinimal.h"

namespace ExoPickups
{
	/** True when a manual F press should take everything (Shift held); false = take exactly one. */
	inline bool ShouldPickupAll(bool bShiftHeld)
	{
		return bShiftHeld;
	}

	/** True when either Shift key is held (the two keys are OR-ed into ShouldPickupAll). */
	inline bool IsPickupAllModifierHeld(bool bLeftShift, bool bRightShift)
	{
		return ShouldPickupAll(bLeftShift || bRightShift);
	}
}
