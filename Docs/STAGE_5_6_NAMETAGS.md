# ExoWorld Stage 5.6 follow-up — floating player nametags + nickname sync (Agent NAMETAGS)

Floating nickname pills above every **other** player's character in multiplayer (listen host and clients), so it is
clear who is who. The local player's own pawn never gets a tag. Real chosen nicknames (profile `DisplayName`) are synced
into the replicated `APlayerState` name so the host sees clients' names and clients see the host's and each other's names.

## Files changed

| File | What |
|---|---|
| `Source/ExoWorld/Core/ExoDisplayName.h` (new) | Header-only `namespace ExoNameTag`: `SanitizeDisplayName()` (trim, strip control chars, collapse whitespace, cap 24 chars, surrogate-safe), `IsPlaceholderName()` (`Player<N>`), `IsDefaultProfileName()` (`Выживший`/`Survivor`), `FallbackName(id)` (`Player<id>`), `IsCustomNickname()`, and the per-machine nickname store `GetLocalProfileName()` / `SetLocalProfileName()` (`GameUserSettings.ini [ExoWorld.Profile] LocalDisplayName`). |
| `Source/ExoWorld/Character/ExoPlayerController.h` | New `UFUNCTION(Server, Reliable) void Server_SetDisplayName(const FString& Name);`, public `SyncDisplayNameToServer()`, private `UpdateDisplayNameSync()` / `ApplyDisplayNameServer()` + sync state (`NameSyncPlayerState`, `NameSyncLastDesired`, `NameSyncLastTime`, `NameSyncPollTimer`). |
| `Source/ExoWorld/Character/ExoPlayerController.cpp` | RPC implementation + `ApplyDisplayNameServer()` (sets `PlayerState->SetPlayerName`, logs `ProfileNameSync: player <id> display name '<Clean>'` once per change), `SyncDisplayNameToServer()` (host/standalone: profile name; remote client: locally stored nickname; sends only on change / new PlayerState, 2 s mismatch retry), `UpdateDisplayNameSync()` polled every 0.5 s from `Tick` for local controllers. |
| `Source/ExoWorld/Stage4/ExoProfileComponent.cpp` | `RequestSetProfile()` stores the chosen nickname on this machine (`ExoNameTag::SetLocalProfileName`) when the owner PC is the local controller, and calls `PC->SyncDisplayNameToServer()` after requesting; `ApplyProfileServer()` and `OnRep_Profile()` also call `SyncDisplayNameToServer()` for local controllers. |
| `Source/ExoWorld/UI/SExoHud.cpp` | Cvars `Exo.UI.NameTags` / `Exo.UI.NameTagDistance`; `ExoHudPrivate::PaintNameTags()` + `ResolveNameTag()` / `FNameTagDraw`; one call in `SExoHud::OnPaint` between `PaintBuildPanel` and `PaintChat`. `ResolveNameTag()` now prefers the replicated PlayerState name (sanitizer moved to `Core/ExoDisplayName.h`). |
| `Docs/STAGE_5_6_NAMETAGS.md` | This document. |

## 1. Nickname sync flow (client → server → everyone)

RPC: `UFUNCTION(Server, Reliable) void AExoPlayerController::Server_SetDisplayName(const FString& Name);`
(implementation `Server_SetDisplayName_Implementation`). Reliable, FString parameter, ~ once per player per session.

```
local player edits name (character editor / menu / pause menu)
  -> UExoProfileComponent::RequestSetProfile(CleanName, Accent)
       -> PC->IsLocalController(): ExoNameTag::SetLocalProfileName(CleanName)        [local machine, GameUserSettings.ini]
       -> authority (standalone / listen host): ApplyProfileServer() -> SyncDisplayNameToServer()
       -> remote client: Server_SetProfile() + SyncDisplayNameToServer()

AExoPlayerController::Tick (every 0.5 s, local controller only)
  -> SyncDisplayNameToServer()
       desired name:
         authority (standalone / listen host) : Profile->GetEffectiveName() (sanitised, <= 24 chars)
         remote client                        : ExoNameTag::GetLocalProfileName() (this machine's stored nickname)
         empty / "Выживший" / "Survivor" / "Player<N>" -> FallbackName(PlayerId) = "Player<id>"
       unchanged PlayerState + unchanged desired name + already matching -> return (no traffic, no log)
       authority: ApplyDisplayNameServer(desired) -> PlayerState->SetPlayerName(desired)
       remote client: Server_SetDisplayName(desired)
                        -> server: ExoNameTag::SanitizeDisplayName(Name, 24)
                           empty / placeholder -> "Player<id>"
                           -> ApplyDisplayNameServer(Clean)
                              -> PlayerState->SetPlayerName(Clean)
                              -> UE_LOG(LogExoWorld, "ProfileNameSync: player %d display name '%s'.")
```

- `APlayerState::SetPlayerName()` (`PlayerNamePrivate`, `ReplicatedUsing=OnRep_PlayerName`, push-model dirty + `ForceNetUpdate`)
  replicates to **every** connection (the owner included), so host and all clients read the same name via
  `PlayerState->GetPlayerName()`.
- The server never trusts the client: the name is re-sanitised in `Server_SetDisplayName_Implementation` and written only
  into the RPC caller's own `PlayerState`.
- Triggers: 0.5 s controller poll (world start, PC/PlayerState (re)creation after travel/respawn/possession, late profile
  load) plus immediate hooks from `RequestSetProfile`, `ApplyProfileServer` (host/standalone) and `OnRep_Profile` (client).
  No per-tick looping sends.
- **Why clients advertise the locally stored nickname:** a remote client's replicated profile is not its own — on the
  server, `UExoProfileComponent::TickComponent` → `LoadFromDisk()` runs for *every* authority PC and reads
  `WorldSaves/<slot>/profile.exop` (the host's single shared profile file for that save slot), so a joining client's
  server-side profile contains the **host's** name (or the `Выживший` placeholder). Echoing that back would label every
  client with the host's nickname. Instead `RequestSetProfile()` (which runs on the player's own machine whenever they
  save a character profile — in singleplayer, as host, or in the pause-menu character editor as a client) records the
  chosen nickname in `GameUserSettings.ini` (`[ExoWorld.Profile] LocalDisplayName`), and a client advertises that value.
- **Why the placeholder is not advertised:** a fresh profile is `Выживший`/`Survivor` for everybody; sending it would
  make all default players indistinguishable. Empty / placeholder names fall back to the unique `Player<id>` (already the
  `AGameModeBase::InitNewPlayer` default), and the HUD renders that as localized `Игрок N` / `Player N`.
- Name change while connected: saving a new name in the pause-menu character editor on a client updates the local store
  in `RequestSetProfile()` and immediately sends `Server_SetDisplayName(new)`; on the host/standalone `ApplyProfileServer`
  updates the profile and `SyncDisplayNameToServer()` writes the new name into the PlayerState.

### What is displayed now

| Viewer | Host | Other clients |
|---|---|---|
| Listen host | (own pawn, no tag) | Client's stored nickname (e.g. `Bob`) if one was saved on that client's machine; otherwise `Игрок 2` / `Player 2` (HUD fallback from `Player<id>`). |
| Client | Host's profile name (e.g. `Alice`) if personalised; otherwise `Игрок 1` / `Player 1`. | Each client's stored nickname; otherwise `Игрок N` / `Player N`. |
| Standalone | — (only one player, nothing drawn) | — |

## 2. HUD: where / when nametags are drawn

- Inside `SExoHud::OnPaint` → after `PaintCompass`, `PaintNetworkPill`, `PaintPickupFeed`, `PaintStats`, `PaintHotbar`,
  `PaintSeatedHint`, `PaintInteractionPrompt`, `PaintProgressBar`, `PaintBuildPanel` and **before** `PaintChat`.
- Layers: shadow on `LayerId`, pill background on `LB`, accent bar + text on `LT` (later draw elements at the same layer
  paint on top, so tags sit above the hotbar / build panel).
- Visibility: `OnPaint` early-outs when `!U->IsHudVisible()` (main menu, full-screen panels such as inventory / spawn
  select) and when `PC->IsHudHidden()` (F1) without open chat. Tags show in Gameplay and (under the pause menu) in Paused.
- `NM_Standalone` / single player: `GameState->PlayerArray.Num() <= 1` early-out → nothing drawn, no work.
  `NM_DedicatedServer` skipped. No per-frame logging.

### Player enumeration (works on host **and** clients)

```
World->GetGameState()->PlayerArray   (replicated to every connection)
  skip PS == PC->PlayerState, PS == nullptr
  Pawn = PS->GetPawn()  (APlayerState::PawnPrivate is filled on clients by APawn::OnRep_PlayerState -> SetPlayerState)
  skip null / not valid / == local pawn / Pawn->IsHidden()
  skip AExoPlayerCharacter::IsDeadState()   (dead / waiting for respawn)
  OtherPC = first AExoPlayerController in World->GetPlayerControllerIterator() with Candidate->PlayerState == PS
            (skipping PC and IsLocalController()); skip if OtherPC && OtherPC->IsDead()
  Head   = Pawn->GetActorLocation() + FVector(0, 0, Capsule->GetScaledCapsuleHalfHeight() + 28 cm)
           (fallback half height 90 cm if the pawn is not an ACharacter / has no capsule)
  skip if FVector::Dist(PC view location, Head) > MaxDist
  PC->ProjectWorldLocationToScreen(Head, Screen, /*bPlayerViewportRelative=*/true) must return true
  skip if Screen is outside [0..W] x [0..H] (behind camera / off screen)
```

Why not only iterate `World->GetPlayerControllerIterator()`: `APlayerController::IsNetRelevantFor()` returns
`this == RealViewer`, i.e. a remote player's `AExoPlayerController` (and its profile component) only exists on the
server/listen host and on that player's own machine. On a client the controller iterator contains only the local PC.
`AGameStateBase::PlayerArray`, `PlayerNamePrivate` and `PlayerId` replicate to everyone, and `APlayerState::GetPawn()`
resolves the remote pawn on clients too.

### Name resolution in `ResolveNameTag()` (in order)

1. **Replicated `PlayerState->GetPlayerName()`** when non-empty and not a `Player<N>` placeholder → real nickname synced
   by `Server_SetDisplayName` (same text on the host and on every client). Accent bar colour =
   `ExoUI::AccentForIndex(PlayerId % 6)` (stable per-player colour; orange for ids ≡ 0 mod 6).
2. **Profile-name heuristic** (only when the remote controller exists locally, i.e. listen host, and the PlayerState name
   is still the placeholder): `OtherPC->GetProfile()->GetEffectiveName()`, rejected if it is the `Выживший`/`Survivor`
   placeholder or identical to the local player's own profile name (guards against the shared `profile.exop` being the
   host's own name). Accent = `ExoUI::AccentForIndex(Profile->AccentIndex)`.
3. **Localised fallback**: `Игрок N` / `Player N` from the replicated `PlayerState->GetPlayerId()`.

Sanitising for display: `ExoNameTag::SanitizeDisplayName(name, 28)`.

## 3. Style, distance, fade, scaling, placement

- `Exo.UI.NameTagDistance` (default 5000 cm = 50 m) is the draw cutoff; clamped to 500..100000 cm.
- Alpha fades linearly from `0.7 × MaxDist` to `MaxDist` (default 3500 → 5000 cm); multiplied into every colour of the tag.
- Size: `DistScale` 1.0 within 12 m, linearly shrinking to 0.80 at `MaxDist`; font `13.5 × S × DistScale` (bold Roboto via
  `ExoUI::DrawText(..., bBold=true)`), pill padding / radius / accent bar scale with the same factor.
- Pill: dark glass `FLinearColor(0.045, 0.050, 0.060, 0.82)`, radius `min(11·S·DistScale, PillH/2)`, 1 px `ColBorder`
  outline, soft `ExoUI::DrawShadow`; left accent bar `3·S·DistScale` wide (`PillH − 12·S·DistScale` tall, rounded ends)
  in the player's accent colour; name in `ExoUI::ColText`, no text shadow.
- Geometry: `PillH = max(textH + 11·S·DistScale, 26·S·DistScale)`, `PillW = 11·S·DistScale (PadL) + BarW + 7·S·DistScale + textW + 12·S·DistScale`.
- Placement: `X = round(Screen.X − PillW/2)`, `Y = round(Screen.Y − PillH − 6·S·DistScale)`, clamped to a `4·S` viewport
  margin so a tag near a screen edge stays fully visible. Screen coordinates come from
  `ProjectWorldLocationToScreen(..., true)` (viewport-relative pixels of the local player, matching the full-viewport
  HUD widget's local coordinates).
- Far → near sort before drawing, max 32 tags per frame. Occlusion is **not** tested (no traces in paint).

## 4. Cvars

| Cvar | Type | Default | Meaning |
|---|---|---|---|
| `Exo.UI.NameTags` | int | `1` | `1` = draw floating nicknames above other players, `0` = off. |
| `Exo.UI.NameTagDistance` | float | `5000` | Max camera-to-head distance in cm (clamped 500..100000); alpha fades over the last 30 % of the range, scale 1.0 → 0.8 from 12 m to the limit. |

Both are `FAutoConsoleVariableRef` in `UI/SExoHud.cpp` (`ECVF_Default`), usable from the dev console or `-ExecCmds`.

## 5. Verification

- Editor build (`Build.bat ExoWorldEditor Win64 Development ... -WaitMutex -FromMsBuild -NoHotReload`): **Succeeded**;
  `SExoHud.cpp`, `ExoProfileComponent.cpp` and `ExoPlayerController.cpp` recompiled after the last edit with no errors or
  warnings. (An earlier attempt failed transiently in another agent's `ExoCharacterMovement.cpp` mid-edit; the next build
  succeeded.)
- Headless self-test (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`,
  exit 0): **`=== Self-test finished: 614 checks, 0 failures ===`** (count includes other agents' additions).
- No automated self-test check was added for `ExoNameTag::SanitizeDisplayName` (optional; `Tests/ExoSelfTestCommandlet.cpp`
  was being edited by another agent at the time).
- Not runtime-tested: no windowed game/editor session, no two-client live multiplayer test, packaged build not rebuilt.

## 6. Limitations / unverified runtime aspects

- **Stored nickname is what a client advertises.** A remote client whose player never saved a character profile on that
  machine has no stored nickname (`GameUserSettings.ini [ExoWorld.Profile] LocalDisplayName` is empty) and appears as
  `Игрок N` / `Player N`. Saving a name in the character editor (singleplayer, as host, or in the pause-menu character
  editor after joining) stores it, and it is advertised from then on / immediately.
- The joined world's replicated profile on a remote client still carries the host's shared `profile.exop` name (existing
  shared-profile behaviour); only the replicated `APlayerState` name is corrected by this sync, so the nametags (and
  anything else reading `GetPlayerName()`) show the player's real nickname while `PC->GetProfile()->DisplayName` in that
  session is unchanged.
- Replayed edge cases not exercised live: reconnect with the same PlayerState (re-sync relies on the mismatch check),
  two players deliberately choosing identical nicknames (both show the same text, different accent colours), a nickname
  that looks like the engine placeholder (`Player123`) is treated as a placeholder and replaced by `Игрок N`.
- `IsDeadState()` on a pawn is not replicated (`bDeadState` is a plain bool), so on clients a dead remote player may still
  show a tag until the pawn is hidden/removed; the host skips dead remote players via the authoritative `OtherPC->IsDead()`.
  Hidden pawns (`Pawn->IsHidden()`) are skipped everywhere.
- Visual result (pill size / spacing / fade at 1080p and 720p, edge clamping) was not inspected on screen; `Screen`
  coordinates assume the HUD widget fills the viewport 1:1 and ignore any Slate DPI scaling (same assumption as the
  existing `Character/ExoHUD.cpp` projection).
- No occlusion test (tags visible through walls within range); paused overlay draws tags under the pause menu.
