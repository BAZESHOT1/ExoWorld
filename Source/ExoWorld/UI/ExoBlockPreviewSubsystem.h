// ExoWorld Stage 5.2 — real 3D block previews for the Inventory → «Строительство» (Build) tab (SExoInventory).
//
// UExoBlockPreviewSubsystem owns a hidden preview stage far below the world that is rendered ONLY by two
// USceneCaptureComponent2D cameras (the stage actor and its mesh are flagged "visible in scene capture only"):
//   - preview actor: UStaticMeshComponent showing the block's real complete mesh (/Game/Construction/Meshes/SM_Con_*)
//     with its own PBR materials, centred and uniformly scaled to a fixed preview size, lit by three fixed studio
//     point lights (warm key / cool fill / orange rim — positioned around the stage so every orbit angle stays lit);
//   - CaptureMain: 256x256 render target, orbiting camera (yaw / pitch) → the rotating preview card;
//   - CaptureThumb: one pre-created 128x128 render target per registry block, fixed 3/4 view → per-block list
//     thumbnails (rendered lazily, one capture per tick, cached per block id). After the first pass drains, one automatic
//     refresh pass (~1.2 s later) re-renders every thumbnail, and every capture is validated by reading the target back
//     (an empty/black result recreates the target and re-captures — up to 5 tries per pass), so thumbnails never stay
//     black even if the very first capture raced asset/shader readiness.
//
// Only the preview actor is drawn (PrimitiveRenderMode = ShowOnlyList + ShowOnlyActors) and only the three studio lights
// on view-lighting-channel 1 affect the captures (the world's sun / skylight / sky / atmosphere are excluded), rendered
// with SCS_FinalColorLDR + manual exposure (-3 EV) over a black background.
//
// SExoInventory paints the render targets directly through FSlateBrush, calls SetMainBlock/SetMainSpin while painting
// the Build tab and SetActive(false) when the tab/widget is hidden. Captures only run while the inventory keeps the
// subsystem "hot" (touched within the last ~0.75 s), so a closed inventory costs nothing.
//
// Headless / null-RHI / dedicated-server worlds do not create the subsystem (ShouldCreateSubsystem) — SExoInventory then
// falls back to the legacy 2D icon + software cube preview.
//
// QA / tuning console variables (ECVF_Cheat, harmless): Exo.UI.PreviewKey / PreviewFill / PreviewRim (candelas),
// PreviewExposure (EV), PreviewLightDist, PreviewFov, PreviewThumbYaw / PreviewThumbPitch, PreviewRefresh (re-render all
// thumbnails once), PreviewLog (1 = log capture stats + per-thumbnail lines).
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoBlockPreviewSubsystem.generated.h"

class AActor;
struct FExoBlockDef;
class UPointLightComponent;
class USceneCaptureComponent2D;
class USceneComponent;
class UStaticMesh;
class UStaticMeshComponent;
class UTexture;
class UTextureRenderTarget2D;

UCLASS()
class EXOWORLD_API UExoBlockPreviewSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	static UExoBlockPreviewSubsystem* Get(const UObject* WorldContext);

	// USubsystem / UTickableWorldSubsystem
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	// ------------------------------------------------------------------ queries
	/** True once the preview stage (actor, mesh, captures, main render target) has been created successfully. */
	bool IsAvailable() const { return bStageReady; }
	/** True while the inventory is painting the Build tab (captures running). */
	bool IsActive() const { return bActive; }
	/** True when the mesh of the current MainBlock is assigned and the main render target holds its render. */
	bool IsMainPreviewReady() const { return bStageReady && bMainMeshReady && MainRT != nullptr; }
	FName GetMainBlock() const { return MainBlockId; }

	// ------------------------------------------------------------------ main rotating preview (preview card)
	/**
	 * Selects the block for the main preview. Returns false when the block is unknown / has no mesh path / the stage
	 * could not be created (caller keeps the legacy software preview). Mesh loading happens on the next Tick.
	 */
	bool SetMainBlock(FName BlockId);
	/** Orbit orientation in degrees: yaw spins around the block (left/right drag), pitch raises/lowers the camera (-75..75). */
	void SetMainSpin(float YawDeg, float PitchDeg);
	/** Main preview colour render target (256x256 RGBA8) or nullptr. Valid until the subsystem is deinitialized. */
	UTexture* GetMainPreviewTexture() const;
	int32 GetMainPreviewSize() const;

	// ------------------------------------------------------------------ per-block 3D thumbnails (block list rows)
	/**
	 * Returns the cached 3D thumbnail texture (128x128 RGBA8) for BlockId. The first call queues a render and returns
	 * nullptr (the row keeps drawing the 2D icon until the capture is done, usually 1-2 frames later).
	 */
	UTexture* GetBlockThumbnail(FName BlockId);
	/** Non-queuing lookup: nullptr until the thumbnail has been rendered. */
	UTexture* FindBlockThumbnail(FName BlockId) const;
	bool HasBlockThumbnail(FName BlockId) const { return ThumbValidated.Contains(BlockId); }
	int32 GetThumbnailSize() const { return ThumbSize; }

	// ------------------------------------------------------------------ activity
	/**
	 * Called from SExoInventory::OnPaint: SetActive(true) marks the subsystem hot and requests captures (also queues
	 * the background preload of all registry thumbnails once); SetActive(false) stops captures immediately.
	 */
	void SetActive(bool bInActive);

	// ------------------------------------------------------------------ diagnostics (QA)
	float GetLastCaptureMs() const { return LastCaptureMs; }
	int32 GetThumbnailCount() const { return ThumbValidated.Num(); }
	int32 GetPendingThumbnailCount() const { return ThumbQueue.Num(); }
	int32 GetMainCaptureCount() const { return MainCaptureCount; }

private:
	// ---- stage lifetime
	bool EnsureStage();
	void DestroyStage();
	void ConfigureCapture(USceneCaptureComponent2D* Capture) const;
	UTextureRenderTarget2D* CreateRenderTarget(int32 Size);
	UStaticMesh* LoadBlockMesh(const FExoBlockDef& Def);
	bool AssignMesh(FName BlockId);
	void PlaceLightsForRadius(float Radius);
	void ComputeCameraTransform(float YawDeg, float PitchDeg, float Radius, FVector& OutLoc, FRotator& OutRot) const;
	void UpdateTunables();

	// ---- capture work
	void EnqueueThumb(FName BlockId, bool bFront);
	void ProcessThumbQueue(double Now);
	void StartThumbRefresh();
	void ValidateThumb(FName BlockId);
	void CaptureMain(double Now);

	// ---- UPROPERTY state (GC-safe references)
	UPROPERTY(Transient)
	TObjectPtr<AActor> PreviewActor;
	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> RootComp;
	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> MeshComp;
	UPROPERTY(Transient)
	TObjectPtr<USceneCaptureComponent2D> CaptureMainComp;
	UPROPERTY(Transient)
	TObjectPtr<USceneCaptureComponent2D> CaptureThumbComp;
	UPROPERTY(Transient)
	TObjectPtr<UPointLightComponent> KeyLight;
	UPROPERTY(Transient)
	TObjectPtr<UPointLightComponent> FillLight;
	UPROPERTY(Transient)
	TObjectPtr<UPointLightComponent> RimLight;
	UPROPERTY(Transient)
	TObjectPtr<UTextureRenderTarget2D> MainRT;
	/** One pre-created 128x128 render target per registry block (created at stage init so the first capture into it works). */
	UPROPERTY(Transient)
	TMap<FName, TObjectPtr<UTextureRenderTarget2D>> Thumbs;
	UPROPERTY(Transient)
	TMap<FName, TObjectPtr<UStaticMesh>> MeshCache;

	// ---- plain state
	bool bStageTried = false;
	bool bStageReady = false;
	bool bActive = false;
	double HotUntil = 0.0;          // subsystem stays hot until this real-time stamp
	double LastMainCaptureTime = 0.0;
	double LastLogTime = 0.0;
	float LastCaptureMs = 0.0f;
	int32 MainCaptureCount = 0;
	int32 ThumbSize = 128;
	float MainFovDeg = 32.0f;

	FName MainBlockId;
	bool bMainDirty = false;        // MainBlockId changed → (re)assign mesh on next tick
	bool bMainMeshReady = false;
	bool bMainNeedsCapture = true;
	float MainYaw = 38.0f;
	float MainPitch = 22.0f;

	FName CurrentMeshBlockId;       // block whose mesh is currently assigned to MeshComp
	float CurrentRadius = 60.0f;    // bounding-sphere radius of the normalised preview mesh

	TArray<FName> ThumbQueue;       // FIFO (visible rows are pushed to the front)
	TSet<FName> ThumbQueued;        // in ThumbQueue
	TSet<FName> ThumbDone;          // captured at least once (RT may still be waiting for validation)
	TSet<FName> ThumbValidated;     // read-back confirmed a non-empty image → rows may draw the RT instead of the 2D icon
	TSet<FName> ThumbFailed;        // no mesh / load failure
	bool bPreloadQueued = false;
	bool bThumbRefreshing = false;  // second pass in progress: re-render blocks that are already marked done
	int32 ThumbRefreshLeft = 1;     // automatic refresh passes still scheduled (one, ~1.2 s after the first pass drains)
	double ThumbPassEndTime = 0.0;  // real-time stamp when the thumbnail queue last drained
	// Thumbnail self-healing: captures are validated by reading the 128x128 target back; an empty (black) result
	// recreates the target and re-captures the block (up to ThumbMaxRetries times).
	TArray<FName> ThumbValidateQueue;
	TSet<FName> ThumbValidateQueued;
	TMap<FName, int32> ThumbRetries;
	TMap<FName, double> ThumbCapturedAt;
	double NextValidateTime = 0.0;

	// tunables (read from Exo.UI.Preview* QA cvars)
	float TuneKeyCd = 36.0f;
	float TuneFillCd = 11.0f;
	float TuneRimCd = 26.0f;
	float TuneExposure = -3.0f;     // manual exposure compensation (EV); studio lights 36/11/26 cd → balanced look
	float TuneKeyRadiusFactor = 3.6f; // light distance as a multiple of the bounding-sphere radius
	float TuneLightRadiusScale = 16.0f; // attenuation radius as a multiple of the bounding-sphere radius
};
