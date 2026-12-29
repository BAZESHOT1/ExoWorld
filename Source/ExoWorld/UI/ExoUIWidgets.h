// ExoWorld UI — widget factory contract. Each screen lives in its own file and is added/removed from the
// viewport exclusively by UExoUISubsystem (centralized state manager).
//   - CreateMainMenuWidget  → UI/SExoMainMenu.cpp   (Agent UI-FOUNDATION)
//   - CreateHudWidget       → UI/SExoHud.cpp        (Agent HUD/CHAT)
//   - CreateInventoryWidget → UI/SExoInventory.cpp  (Agent INVENTORY-UI)
//   - CreateControlPanelWidget → UI/SExoControlPanel.cpp (Stage 5 structure control panel modal)
//   - CreateBasePanelWidget    → UI/SExoBasePanel.cpp     (Stage 5.2 base control panel modal)
//   - CreateSpawnSelectWidget  → UI/SExoSpawnSelect.cpp   (Stage 5.2 death / respawn point selection modal)
#pragma once

#include "CoreMinimal.h"
#include "Widgets/SWidget.h"

class UExoUISubsystem;

namespace ExoUI
{
	TSharedRef<SWidget> CreateMainMenuWidget(UExoUISubsystem* UISubsystem);
	TSharedRef<SWidget> CreateHudWidget(UExoUISubsystem* UISubsystem);
	TSharedRef<SWidget> CreateInventoryWidget(UExoUISubsystem* UISubsystem);
	TSharedRef<SWidget> CreateControlPanelWidget(UExoUISubsystem* UISubsystem);
	TSharedRef<SWidget> CreateBasePanelWidget(UExoUISubsystem* UISubsystem);
	TSharedRef<SWidget> CreateSpawnSelectWidget(UExoUISubsystem* UISubsystem);
}
