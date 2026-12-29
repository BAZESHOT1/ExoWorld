// ExoWorld Stage 5.5 (Agent PICKUPS) — self-test helpers for the chunk pickup assets + visual mapping.
// Optional wiring: the integrator calls ExoPickups::SelfTests(Pass, Fail) from ExoSelfTestCommandlet.cpp.
#pragma once

#include "CoreMinimal.h"

namespace ExoPickups
{
	/** Fills OutPass / OutFail with one line per check (chunk mesh assets, visual path mapping, cube fallback). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
