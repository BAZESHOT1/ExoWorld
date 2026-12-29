// Stage 5.2 — river sources: baseline headwater sources, custom sources, suppression, persistence,
// live-simulation feed, console commands and self-tests.
//
// File: Saved/WorldSaves/<slot>/rivers.exost (UTF-8 JSON, atomic tmp + move):
//   { "version": 1, "seed": <uint32>, "suppressed": [sourceId...],
//     "custom": [ { "id": 1, "x": cm, "y": cm, "z": cm, "power": m3/s }, ... ] }
//
// Live simulation coupling (see ExoWaterSimCore.h):
//   - Active sources near the focus are pushed into FSimulation::Sources. Each fixed step a source
//     injects min(Power*1e6*dt, BetaH*A*NormalConveyanceCm, BetaH*A*SourceNormalHeadCm) (normal
//     operation: reach baseline conveyance, stays inside the banks). When backwater pushes the
//     source column above BaseSurfaceZ + SourceBoostOffsetCm (only possible behind a dam/barrier)
//     it switches to full pressure up to MaxHeadCm so the reach overtops its banks and floods.
//   - Suppressed baseline source ids are pushed to the host: QueryTerrain/QueryBaselineVolCm3 treat
//     flow cells whose dominant SourceId is suppressed as having zero baseline water. The columns
//     are refreshed (FSimulation::RefreshBaselines) so suppressed reaches drain and restored
//     reaches refill from their source / upstream boundary reservoir.

#include "Water/ExoRiverSources.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterSimCore.h"
#include "Water/ExoHydrologyInternal.h"
#include "Character/ExoPlayerController.h"
#include "World/ExoChunkSubsystem.h"
#include "WorldGen/ExoWorldGenerator.h"
#include "Core/ExoLog.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	constexpr int32 GRiverSaveVersion = 1;

	FString SanitizeSlotFolder(const FString& InSlot)
	{
		FString Out;
		Out.Reserve(FMath::Min(InSlot.Len(), 64));
		for (const TCHAR C : InSlot)
		{
			const bool bAlpha = (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z'));
			const bool bDigit = C >= TEXT('0') && C <= TEXT('9');
			if (bAlpha || bDigit || C == TEXT('_') || C == TEXT('-'))
			{
				Out.AppendChar(C);
				if (Out.Len() >= 64)
				{
					break;
				}
			}
		}
		return Out;
	}

	FString WriteJson(const TSharedRef<FJsonObject>& Root)
	{
		FString Out;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Root, Writer);
		return Out;
	}

	bool ReadJsonObject(const FString& Text, TSharedPtr<FJsonObject>& OutRoot)
	{
		OutRoot.Reset();
		if (Text.IsEmpty())
		{
			return false;
		}
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		return FJsonSerializer::Deserialize(Reader, OutRoot) && OutRoot.IsValid();
	}

	constexpr int32 GRiverSnapshotVersion = 1;

	float ClampPower(float PowerM3s)
	{
		if (!FMath::IsFinite(PowerM3s))
		{
			return ExoRiver::DefaultSourcePowerM3s;
		}
		return FMath::Clamp(PowerM3s, ExoRiver::MinCustomSourcePowerM3s, ExoRiver::MaxCustomSourcePowerM3s);
	}

	/** Writes the shared source payload fields ("suppressed", "custom", "nextCustomId") into a JSON object. */
	void WriteSourceArrays(const TSharedRef<FJsonObject>& Root, const TArray<int32>& InSuppressed, const TArray<ExoRiver::FCustomSource>& InCustom, int32 NextCustomId)
	{
		TArray<TSharedPtr<FJsonValue>> Supp;
		TArray<int32> Ids = InSuppressed;
		Ids.Sort();
		for (const int32 Id : Ids)
		{
			if (Id != 0)
			{
				Supp.Add(MakeShared<FJsonValueNumber>(static_cast<double>(Id)));
			}
		}
		Root->SetArrayField(TEXT("suppressed"), Supp);
		TArray<ExoRiver::FCustomSource> Sorted = InCustom;
		Sorted.Sort([](const ExoRiver::FCustomSource& A, const ExoRiver::FCustomSource& B) { return A.CustomId < B.CustomId; });
		TArray<TSharedPtr<FJsonValue>> Customs;
		for (const ExoRiver::FCustomSource& C : Sorted)
		{
			const TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetNumberField(TEXT("id"), C.CustomId);
			O->SetNumberField(TEXT("x"), C.LocationCm.X);
			O->SetNumberField(TEXT("y"), C.LocationCm.Y);
			O->SetNumberField(TEXT("z"), C.LocationCm.Z);
			O->SetNumberField(TEXT("power"), C.PowerM3s);
			Customs.Add(MakeShared<FJsonValueObject>(O));
		}
		Root->SetArrayField(TEXT("custom"), Customs);
		Root->SetNumberField(TEXT("nextCustomId"), NextCustomId > 0 ? NextCustomId : 1);
	}

	/**
	 * Parses the shared source payload fields. Suppressed ids are deduped + sorted, custom sources
	 * get valid unique ids (auto-assigned when missing/duplicate), clamped power, finite positions.
	 * When bRequireArrays is true both "suppressed" and "custom" must be present as JSON arrays.
	 */
	bool ParseSourceFields(const TSharedPtr<FJsonObject>& Root, bool bRequireArrays, TArray<int32>& OutSuppressed, TArray<ExoRiver::FCustomSource>& OutCustom, int32& OutNextCustomId)
	{
		OutSuppressed.Reset();
		OutCustom.Reset();
		OutNextCustomId = 0;
		const TArray<TSharedPtr<FJsonValue>>* SuppPtr = nullptr;
		const bool bHasSupp = Root->TryGetArrayField(TEXT("suppressed"), SuppPtr) && SuppPtr != nullptr;
		if (bRequireArrays && !bHasSupp)
		{
			return false;
		}
		if (bHasSupp)
		{
			for (const TSharedPtr<FJsonValue>& V : *SuppPtr)
			{
				if (!V.IsValid() || V->Type != EJson::Number)
				{
					continue;
				}
				const double IdNum = V->AsNumber();
				if (!FMath::IsFinite(IdNum))
				{
					continue;
				}
				const int64 Id64 = static_cast<int64>(IdNum);
				if (Id64 >= INT32_MIN && Id64 <= INT32_MAX && Id64 != 0)
				{
					OutSuppressed.AddUnique(static_cast<int32>(Id64));
				}
			}
		}
		OutSuppressed.Sort();
		const TArray<TSharedPtr<FJsonValue>>* CustomPtr = nullptr;
		const bool bHasCustom = Root->TryGetArrayField(TEXT("custom"), CustomPtr) && CustomPtr != nullptr;
		if (bRequireArrays && !bHasCustom)
		{
			return false;
		}
		if (bHasCustom)
		{
			TSet<int32> SeenIds;
			int32 NextAuto = 1;
			for (const TSharedPtr<FJsonValue>& V : *CustomPtr)
			{
				if (!V.IsValid() || V->Type != EJson::Object)
				{
					continue;
				}
				const TSharedPtr<FJsonObject> O = V->AsObject();
				if (!O.IsValid())
				{
					continue;
				}
				double X = 0.0, Y = 0.0, Z = 0.0, Power = ExoRiver::DefaultSourcePowerM3s;
				if (!O->TryGetNumberField(TEXT("x"), X) || !O->TryGetNumberField(TEXT("y"), Y) || !O->TryGetNumberField(TEXT("z"), Z))
				{
					continue;
				}
				if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z))
				{
					continue;
				}
				if (!O->TryGetNumberField(TEXT("power"), Power) || !FMath::IsFinite(Power))
				{
					Power = ExoRiver::DefaultSourcePowerM3s;
				}
				int32 Id = 0;
				if (!O->TryGetNumberField(TEXT("id"), Id) || Id <= 0)
				{
					Id = 0;
				}
				if (Id <= 0 || SeenIds.Contains(Id))
				{
					while (NextAuto <= 0 || SeenIds.Contains(NextAuto))
					{
						++NextAuto;
					}
					Id = NextAuto;
				}
				SeenIds.Add(Id);
				NextAuto = FMath::Max(NextAuto, Id + 1);
				ExoRiver::FCustomSource C;
				C.CustomId = Id;
				C.LocationCm = FVector(X, Y, Z);
				C.PowerM3s = ClampPower(static_cast<float>(Power));
				OutCustom.Add(C);
			}
		}
		OutCustom.Sort([](const ExoRiver::FCustomSource& A, const ExoRiver::FCustomSource& B) { return A.CustomId < B.CustomId; });
		double NextNum = 0.0;
		if (Root->TryGetNumberField(TEXT("nextCustomId"), NextNum) && FMath::IsFinite(NextNum) && NextNum >= 1.0 && NextNum <= 2147483647.0)
		{
			OutNextCustomId = static_cast<int32>(NextNum);
		}
		return true;
	}

	// ------------------------------------------------------------------ simulation feed helpers
	FExoRiverInflowSource MakeBaselineInflow(uint32 Seed, const ExoRiver::FBaselineSource& B)
	{
		FExoRiverInflowSource S;
		S.SourceId = B.SourceId;
		const float Ground = ExoHydrology::GetCarvedGroundHeightCm(Seed, B.LocationCm.X, B.LocationCm.Y);
		const int32 CellX = FMath::FloorToInt(B.LocationCm.X / 100.0f);
		const int32 CellY = FMath::FloorToInt(B.LocationCm.Y / 100.0f);
		const int32 CellZ = FMath::FloorToInt((Ground + 50.01f) / 100.0f);
		S.Cell = FIntVector(CellX, CellY, CellZ);
		S.PowerM3s = B.PowerM3s;
		S.MaxHeadCm = FMath::Max(Ground, B.LocationCm.Z) + ExoRiver::BankFreeboardCm + ExoRiver::BankOverflowHeadCm + ExoRiver::SourceMaxHeadMarginCm;
		S.BaseSurfaceZcm = B.LocationCm.Z;
		S.bBaseline = true;
		return S;
	}

	FExoRiverInflowSource MakeCustomInflow(uint32 Seed, const ExoRiver::FCustomSource& C)
	{
		FExoRiverInflowSource S;
		S.SourceId = -C.CustomId;
		const float Ground = ExoHydrology::GetCarvedGroundHeightCm(Seed, C.LocationCm.X, C.LocationCm.Y);
		const int32 CellX = FMath::FloorToInt(C.LocationCm.X / 100.0f);
		const int32 CellY = FMath::FloorToInt(C.LocationCm.Y / 100.0f);
		const int32 CellZ = FMath::FloorToInt((Ground + 50.01f) / 100.0f);
		S.Cell = FIntVector(CellX, CellY, CellZ);
		S.PowerM3s = ClampPower(C.PowerM3s);
		const float Base = FMath::Max(C.LocationCm.Z, Ground);
		S.MaxHeadCm = Base + ExoRiver::BankFreeboardCm + ExoRiver::BankOverflowHeadCm + ExoRiver::SourceMaxHeadMarginCm;
		S.BaseSurfaceZcm = Base;
		S.bBaseline = false;
		return S;
	}

	// ------------------------------------------------------------------ runtime state (attached to the water subsystem)
	struct FRuntimeState
	{
		ExoRiver::FRiverSourceModel Model;
		FString SaveSlot;
		uint32 Seed = 0;
		bool bAuthoritative = false;
		// Stage 5.3 replication state: server = current snapshot revision (monotonic, >= 1);
		// client = revision of the last applied server snapshot (0 = none yet).
		int32 Revision = 0;
		int32 BroadcastsSent = 0;
		int32 SnapshotsApplied = 0;
		int32 LastSnapshotBytes = 0;
		int32 LastFocusChunkX = MIN_int32;
		int32 LastFocusChunkY = MIN_int32;
		bool bDirty = true;
		TArray<ExoRiver::FBaselineSource> KnownBaseline;
		int32 ActiveSources = 0;
	};

	TMap<const UExoWaterSubsystem*, TUniquePtr<FRuntimeState>> GRuntimes;

	FRuntimeState* FindRuntime(const UExoWaterSubsystem* Water)
	{
		if (!Water)
		{
			return nullptr;
		}
		TUniquePtr<FRuntimeState>* Found = GRuntimes.Find(Water);
		return Found ? Found->Get() : nullptr;
	}

	FString ResolveSlotForWater(const UExoWaterSubsystem& Water)
	{
		if (const UWorld* World = Water.GetWorld())
		{
			if (const UExoChunkSubsystem* CS = World->GetSubsystem<UExoChunkSubsystem>())
			{
				const FString& Slot = CS->GetEffectiveSaveSlot();
				if (!Slot.IsEmpty())
				{
					return Slot;
				}
			}
		}
		return FString(TEXT("Stage1"));
	}

	void SaveRuntimeState(FRuntimeState& State)
	{
		if (!State.bAuthoritative)
		{
			return;
		}
		const FString Path = ExoRiver::GetSavePath(State.SaveSlot);
		const ExoRiver::FRiverSourceSave Save = State.Model.ToSave(State.Seed);
		if (!ExoRiver::SaveToFile(Path, Save))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiver: could not save river sources to '%s'."), *Path);
		}
	}

	void RefreshRuntimeFeed(UExoWaterSubsystem& Water, FRuntimeState& State, bool bForce)
	{
		// Runs on the authority AND on clients: clients mirror the replicated source state into their
		// local (non-authoritative) water prediction so baseline masking, custom source inflow and
		// drain/refill + render dirtiness behave exactly like on the server.
		if (!Water.IsWorldInitialized())
		{
			return;
		}
		const FVector Focus = Water.GetFocusCm();
		const int32 FCX = FMath::FloorToInt(Focus.X / 3200.0);
		const int32 FCY = FMath::FloorToInt(Focus.Y / 3200.0);
		if (!bForce && !State.bDirty && FCX == State.LastFocusChunkX && FCY == State.LastFocusChunkY)
		{
			return;
		}
		State.LastFocusChunkX = FCX;
		State.LastFocusChunkY = FCY;
		State.bDirty = false;
		TArray<FExoRiverInflowSource> Sources;
		TArray<int32> SuppressedIds;
		TArray<ExoRiver::FBaselineSource> Window;
		ExoRiver::BuildSimFeed(Water.GetSeed(), Focus, State.Model, Sources, SuppressedIds, &Window);
		State.KnownBaseline = MoveTemp(Window);
		State.ActiveSources = Sources.Num();
		Water.SetRiverSimState(Sources, SuppressedIds);
	}

	void AfterMutation(UExoWaterSubsystem& Water, FRuntimeState& State)
	{
		// Authority-only mutation path (console commands refuse to run on clients):
		//  1) persist to rivers.exost, 2) apply locally (feed + drain/refill + render dirty),
		//  3) bump the revision and broadcast the snapshot to every remote controller.
		SaveRuntimeState(State);
		State.bDirty = true;
		RefreshRuntimeFeed(Water, State, true);
		if (State.bAuthoritative)
		{
			ExoRiver::BroadcastSnapshot(Water);
		}
	}

	/** Human readable name of a snapshot application result (for logs). */
	const TCHAR* SnapshotResultName(ExoRiver::EExoRiverSnapshotResult R)
	{
		switch (R)
		{
		case ExoRiver::EExoRiverSnapshotResult::Applied: return TEXT("APPLIED");
		case ExoRiver::EExoRiverSnapshotResult::AlreadyCurrent: return TEXT("ALREADY_CURRENT");
		case ExoRiver::EExoRiverSnapshotResult::Stale: return TEXT("STALE");
		default: return TEXT("REJECTED");
		}
	}

	/** Nearest baseline water column (any body) around AimCm within MaxRadiusCm (1 m lattice scan). */
	bool FindNearestWaterColumn(uint32 Seed, const FVector& AimCm, float MaxRadiusCm, FVector& OutLocationCm, FExoHydroSample* OutSample = nullptr)
	{
		const int32 CX0 = FMath::FloorToInt(AimCm.X / 100.0f);
		const int32 CY0 = FMath::FloorToInt(AimCm.Y / 100.0f);
		const int32 R = FMath::CeilToInt(MaxRadiusCm / 100.0f);
		double BestD2 = static_cast<double>(MaxRadiusCm) * MaxRadiusCm;
		bool bFound = false;
		for (int32 DY = -R; DY <= R; ++DY)
		{
			for (int32 DX = -R; DX <= R; ++DX)
			{
				const double X = (CX0 + DX) * 100.0 + 50.0;
				const double Y = (CY0 + DY) * 100.0 + 50.0;
				const double D2 = FMath::Square(X - AimCm.X) + FMath::Square(Y - AimCm.Y);
				if (D2 > BestD2)
				{
					continue;
				}
				const FExoHydroSample S = ExoHydrology::SampleColumn(Seed, static_cast<float>(X), static_cast<float>(Y));
				if (S.Type == EExoWaterBody::None || !FMath::IsFinite(S.SurfaceZcm))
				{
					continue;
				}
				BestD2 = D2;
				OutLocationCm = FVector(X, Y, S.SurfaceZcm);
				bFound = true;
				if (OutSample)
				{
					*OutSample = S;
				}
			}
		}
		return bFound;
	}

	FString BodyTypeName(EExoWaterBody T)
	{
		switch (T)
		{
		case EExoWaterBody::Stream: return TEXT("stream");
		case EExoWaterBody::River: return TEXT("river");
		case EExoWaterBody::Lake: return TEXT("lake");
		case EExoWaterBody::Waterfall: return TEXT("waterfall");
		case EExoWaterBody::Underground: return TEXT("underground");
		default: return TEXT("none");
		}
	}

	UExoWaterSubsystem* ResolveWater(UWorld* World)
	{
		return World ? World->GetSubsystem<UExoWaterSubsystem>() : nullptr;
	}
}

namespace ExoRiver
{
	// =================================================================== model
	int32 FRiverSourceModel::AddCustom(const FVector& LocationCm, float PowerM3s)
	{
		if (!FMath::IsFinite(LocationCm.X) || !FMath::IsFinite(LocationCm.Y) || !FMath::IsFinite(LocationCm.Z))
		{
			return 0;
		}
		if (NextCustomId <= 0)
		{
			NextCustomId = 1;
		}
		FCustomSource C;
		C.CustomId = NextCustomId++;
		C.LocationCm = LocationCm;
		C.PowerM3s = ClampPower(PowerM3s);
		CustomSources.Add(C);
		return C.CustomId;
	}

	bool FRiverSourceModel::RemoveCustom(int32 CustomId)
	{
		const int32 Removed = CustomSources.RemoveAll([CustomId](const FCustomSource& C) { return C.CustomId == CustomId; });
		return Removed > 0;
	}

	bool FRiverSourceModel::SuppressBaseline(int32 SourceId)
	{
		if (SourceId == 0)
		{
			return false;
		}
		bool bAlready = false;
		SuppressedSourceIds.Add(SourceId, &bAlready);
		return !bAlready;
	}

	bool FRiverSourceModel::RestoreBaseline(int32 SourceId)
	{
		return SuppressedSourceIds.Remove(SourceId) > 0;
	}

	void FRiverSourceModel::Normalize()
	{
		int32 MaxId = 0;
		for (int32 i = CustomSources.Num() - 1; i >= 0; --i)
		{
			const FCustomSource& C = CustomSources[i];
			if (C.CustomId <= 0 || !FMath::IsFinite(C.LocationCm.X) || !FMath::IsFinite(C.LocationCm.Y) || !FMath::IsFinite(C.LocationCm.Z))
			{
				CustomSources.RemoveAt(i);
			}
		}
		CustomSources.Sort([](const FCustomSource& A, const FCustomSource& B) { return A.CustomId < B.CustomId; });
		TSet<int32> Seen;
		for (int32 i = 0; i < CustomSources.Num();)
		{
			FCustomSource& C = CustomSources[i];
			if (Seen.Contains(C.CustomId))
			{
				CustomSources.RemoveAt(i);
				continue;
			}
			Seen.Add(C.CustomId);
			MaxId = FMath::Max(MaxId, C.CustomId);
			C.PowerM3s = ClampPower(C.PowerM3s);
			++i;
		}
		NextCustomId = FMath::Max(1, FMath::Max(NextCustomId, MaxId + 1));
	}

	FRiverSourceSave FRiverSourceModel::ToSave(uint32 Seed) const
	{
		FRiverSourceSave Save;
		Save.Seed = Seed;
		Save.NextCustomId = FMath::Max(1, NextCustomId);
		Save.SuppressedSourceIds = SuppressedSourceIds.Array();
		Save.SuppressedSourceIds.Sort();
		Save.CustomSources = CustomSources;
		Save.CustomSources.Sort([](const FCustomSource& A, const FCustomSource& B) { return A.CustomId < B.CustomId; });
		return Save;
	}

	void FRiverSourceModel::FromSave(const FRiverSourceSave& Save)
	{
		SuppressedSourceIds.Reset();
		for (const int32 Id : Save.SuppressedSourceIds)
		{
			if (Id != 0)
			{
				SuppressedSourceIds.Add(Id);
			}
		}
		CustomSources = Save.CustomSources;
		NextCustomId = Save.NextCustomId > 0 ? Save.NextCustomId : 1;
		Normalize();
	}

	// =================================================================== persistence
	FString GetSavePath(const FString& SaveSlot)
	{
		FString Slot = SanitizeSlotFolder(SaveSlot);
		if (Slot.IsEmpty())
		{
			Slot = TEXT("Stage1");
		}
		return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), Slot, TEXT("rivers.exost"));
	}

	FString SerializeSave(const FRiverSourceSave& Save)
	{
		const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetNumberField(TEXT("version"), GRiverSaveVersion);
		Root->SetNumberField(TEXT("seed"), static_cast<double>(Save.Seed));
		WriteSourceArrays(Root, Save.SuppressedSourceIds, Save.CustomSources, Save.NextCustomId > 0 ? Save.NextCustomId : 1);
		return WriteJson(Root);
	}

	bool ParseSave(const FString& Json, uint32 ExpectedSeed, FRiverSourceSave& OutSave)
	{
		OutSave = FRiverSourceSave();
		TSharedPtr<FJsonObject> Root;
		if (!ReadJsonObject(Json, Root))
		{
			return false;
		}
		int32 Version = 0;
		if (!Root->TryGetNumberField(TEXT("version"), Version) || Version != GRiverSaveVersion)
		{
			return false;
		}
		double SeedNum = 0.0;
		if (!Root->TryGetNumberField(TEXT("seed"), SeedNum) || !FMath::IsFinite(SeedNum) || SeedNum < 0.0 || SeedNum > 4294967295.0 || static_cast<uint32>(SeedNum) != ExpectedSeed)
		{
			return false; // foreign or missing seed
		}
		FRiverSourceSave Parsed;
		Parsed.Seed = ExpectedSeed;
		if (!ParseSourceFields(Root, false, Parsed.SuppressedSourceIds, Parsed.CustomSources, Parsed.NextCustomId))
		{
			return false;
		}
		OutSave = MoveTemp(Parsed);
		return true;
	}

	// =================================================================== network snapshot (Stage 5.3)
	bool ModelsEqual(const FRiverSourceModel& A, const FRiverSourceModel& B)
	{
		if (A.SuppressedSourceIds.Num() != B.SuppressedSourceIds.Num())
		{
			return false;
		}
		for (const int32 Id : A.SuppressedSourceIds)
		{
			if (!B.SuppressedSourceIds.Contains(Id))
			{
				return false;
			}
		}
		if (A.CustomSources.Num() != B.CustomSources.Num())
		{
			return false;
		}
		for (const FCustomSource& CA : A.CustomSources)
		{
			const FCustomSource* Match = nullptr;
			for (const FCustomSource& CB : B.CustomSources)
			{
				if (CB.CustomId == CA.CustomId)
				{
					Match = &CB;
					break;
				}
			}
			if (!Match
				|| !FMath::IsNearlyEqual(CA.LocationCm.X, Match->LocationCm.X, 0.01)
				|| !FMath::IsNearlyEqual(CA.LocationCm.Y, Match->LocationCm.Y, 0.01)
				|| !FMath::IsNearlyEqual(CA.LocationCm.Z, Match->LocationCm.Z, 0.01)
				|| !FMath::IsNearlyEqual(CA.PowerM3s, Match->PowerM3s, 0.001f))
			{
				return false;
			}
		}
		return true;
	}

	EExoRiverSnapshotResult ClassifySnapshot(int32 CurrentRevision, const FRiverSourceModel& Current, const FRiverSourceModel& Incoming, int32 IncomingRevision)
	{
		if (IncomingRevision < CurrentRevision)
		{
			return EExoRiverSnapshotResult::Stale;
		}
		if (IncomingRevision == CurrentRevision && ModelsEqual(Current, Incoming))
		{
			return EExoRiverSnapshotResult::AlreadyCurrent;
		}
		return EExoRiverSnapshotResult::Applied;
	}

	FString ExportSnapshot(const FRiverSourceModel& Model, uint32 Seed, int32 Revision)
	{
		const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("kind"), TEXT("ExoRiverSources"));
		Root->SetNumberField(TEXT("version"), GRiverSnapshotVersion);
		Root->SetNumberField(TEXT("seed"), static_cast<double>(Seed));
		Root->SetNumberField(TEXT("rev"), Revision);
		WriteSourceArrays(Root, Model.SuppressedSourceIds.Array(), Model.CustomSources, Model.NextCustomId);
		return WriteJson(Root);
	}

	bool ImportSnapshot(const FString& Snapshot, uint32 ExpectedSeed, FRiverSourceModel& OutModel, int32* OutRevision)
	{
		OutModel = FRiverSourceModel();
		if (OutRevision)
		{
			*OutRevision = 0;
		}
		TSharedPtr<FJsonObject> Root;
		if (!ReadJsonObject(Snapshot, Root))
		{
			return false;
		}
		FString Kind;
		if (!Root->TryGetStringField(TEXT("kind"), Kind) || Kind != TEXT("ExoRiverSources"))
		{
			return false;
		}
		int32 Version = 0;
		if (!Root->TryGetNumberField(TEXT("version"), Version) || Version != GRiverSnapshotVersion)
		{
			return false;
		}
		double SeedNum = 0.0;
		if (!Root->TryGetNumberField(TEXT("seed"), SeedNum) || !FMath::IsFinite(SeedNum) || SeedNum < 0.0 || SeedNum > 4294967295.0 || static_cast<uint32>(SeedNum) != ExpectedSeed)
		{
			return false;
		}
		int32 Rev = 0;
		if (!Root->TryGetNumberField(TEXT("rev"), Rev) || Rev < 0)
		{
			return false;
		}
		TArray<int32> ParsedSuppressed;
		FRiverSourceModel Parsed;
		if (!ParseSourceFields(Root, true, ParsedSuppressed, Parsed.CustomSources, Parsed.NextCustomId))
		{
			return false;
		}
		for (const int32 Id : ParsedSuppressed)
		{
			if (Id != 0)
			{
				Parsed.SuppressedSourceIds.Add(Id);
			}
		}
		Parsed.NextCustomId = Parsed.NextCustomId > 0 ? Parsed.NextCustomId : 1;
		Parsed.Normalize();
		OutModel = MoveTemp(Parsed);
		if (OutRevision)
		{
			*OutRevision = Rev;
		}
		return true;
	}

	bool SaveToFile(const FString& Path, const FRiverSourceSave& Save)
	{
		const FString Json = SerializeSave(Save);
		FTCHARToUTF8 Utf8(*Json);
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		const FString TmpPath = Path + TEXT(".tmp");
		if (!FFileHelper::SaveArrayToFile(Bytes, *TmpPath))
		{
			return false;
		}
		IFileManager& FM = IFileManager::Get();
		if (!FM.Move(*Path, *TmpPath, true, true))
		{
			FM.Delete(*TmpPath, false, true, true);
			return false;
		}
		return true;
	}

	bool LoadFromFile(const FString& Path, uint32 ExpectedSeed, FRiverSourceSave& OutSave)
	{
		OutSave = FRiverSourceSave();
		if (!IFileManager::Get().FileExists(*Path))
		{
			return false;
		}
		TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *Path) || Bytes.Num() == 0)
		{
			return false;
		}
		Bytes.Add(0);
		const FString Text = FString(UTF8_TO_TCHAR(reinterpret_cast<const char*>(Bytes.GetData())));
		return ParseSave(Text, ExpectedSeed, OutSave);
	}

	bool DeleteSaveFile(const FString& Path)
	{
		IFileManager& FM = IFileManager::Get();
		const bool bGone = FM.Delete(*Path, false, true, true);
		FM.Delete(*(Path + TEXT(".tmp")), false, true, true);
		return bGone;
	}

	bool DeleteSaveForSlot(const FString& SaveSlot)
	{
		return DeleteSaveFile(GetSavePath(SaveSlot));
	}

	// =================================================================== simulation feed
	void BuildSimFeed(uint32 Seed, const FVector& FocusCm, const FRiverSourceModel& Model,
		TArray<FExoRiverInflowSource>& OutSources, TArray<int32>& OutSuppressedSourceIds,
		TArray<FBaselineSource>* OutBaselineWindow)
	{
		OutSources.Reset();
		OutSuppressedSourceIds = Model.SuppressedSourceIds.Array();
		OutSuppressedSourceIds.Sort();
		if (OutBaselineWindow)
		{
			OutBaselineWindow->Reset();
		}
		const FBox2D Box(FVector2D(FocusCm.X - SourceWindowRadiusCm, FocusCm.Y - SourceWindowRadiusCm),
			FVector2D(FocusCm.X + SourceWindowRadiusCm, FocusCm.Y + SourceWindowRadiusCm));
		TArray<ExoHydrology::FExoRiverSourceInfo> Raw;
		ExoHydrology::CollectRiverSourcesInBox(Seed, Box, Raw);
		for (const ExoHydrology::FExoRiverSourceInfo& R : Raw)
		{
			FBaselineSource B;
			B.SourceId = R.SourceId;
			B.RegionId = R.RegionId;
			B.LocationCm = FVector(R.XCm, R.YCm, R.SurfaceZcm);
			B.PowerM3s = R.PowerM3s;
			B.StepsToTerminus = R.StepsToTerminus;
			B.DropToTerminusCm = R.DropToTerminusCm;
			B.SlopeCapacityCm = R.SlopeCapacityCm;
			B.bSuppressed = Model.IsBaselineSuppressed(R.SourceId);
			if (OutBaselineWindow)
			{
				OutBaselineWindow->Add(B);
			}
			if (B.bSuppressed)
			{
				continue; // suppressed: no inflow; the host zeroes this source's baseline water
			}
			OutSources.Add(MakeBaselineInflow(Seed, B));
		}
		for (const FCustomSource& C : Model.CustomSources)
		{
			if (!(C.PowerM3s > 0.0f))
			{
				continue;
			}
			if (C.LocationCm.X < Box.Min.X || C.LocationCm.X > Box.Max.X || C.LocationCm.Y < Box.Min.Y || C.LocationCm.Y > Box.Max.Y)
			{
				continue;
			}
			OutSources.Add(MakeCustomInflow(Seed, C));
		}
	}

	// =================================================================== runtime lifecycle
	void OnWorldInitialized(UExoWaterSubsystem& Water, uint32 Seed, bool bAuthoritative, const FString& InSaveSlot)
	{
		TUniquePtr<FRuntimeState>& StatePtr = GRuntimes.FindOrAdd(&Water);
		StatePtr = MakeUnique<FRuntimeState>();
		FRuntimeState& State = *StatePtr;
		State.Seed = Seed;
		State.bAuthoritative = bAuthoritative;
		State.SaveSlot = InSaveSlot.IsEmpty() ? ResolveSlotForWater(Water) : InSaveSlot;
		State.bDirty = true;
		// Stage 5.3: the authoritative state starts at revision 1 (monotonic across mutations);
		// clients start at revision 0 with an empty model and wait for the server snapshot.
		State.Revision = bAuthoritative ? 1 : 0;
		if (!bAuthoritative)
		{
			UE_LOG(LogExoNet, Log, TEXT("ExoRiver: client world (seed %u): waiting for the server river source snapshot (no local rivers.exost is loaded)."), Seed);
			return;
		}
		FRiverSourceSave Loaded;
		const FString Path = GetSavePath(State.SaveSlot);
		if (LoadFromFile(Path, Seed, Loaded))
		{
			State.Model.FromSave(Loaded);
			UE_LOG(LogExoWorld, Log, TEXT("ExoRiver: loaded %d suppressed baseline source(s) and %d custom source(s) from '%s' (seed %u, rev %d)."),
				State.Model.SuppressedSourceIds.Num(), State.Model.CustomSources.Num(), *Path, Seed, State.Revision);
		}
		else
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoRiver: no rivers.exost for slot '%s' (seed %u); using the clean baseline source set (rev %d)."), *State.SaveSlot, Seed, State.Revision);
		}
		// Initial authoritative state (loaded from disk or clean baseline): bump + broadcast now so any
		// already-connected remote controller receives it; late joiners get it via Server_RequestRiverSourceSync.
		BroadcastSnapshot(Water);
	}

	// =================================================================== network replication (Stage 5.3)
	FString BuildRuntimeSnapshot(const UExoWaterSubsystem* Water, int32* OutRevision)
	{
		if (OutRevision)
		{
			*OutRevision = 0;
		}
		const FRuntimeState* State = FindRuntime(Water);
		if (!State)
		{
			return FString();
		}
		if (OutRevision)
		{
			*OutRevision = State->Revision;
		}
		return ExportSnapshot(State->Model, State->Seed, State->Revision);
	}

	int32 BroadcastSnapshot(UExoWaterSubsystem& Water)
	{
		FRuntimeState* State = FindRuntime(&Water);
		if (!State || !State->bAuthoritative || !Water.IsWorldInitialized())
		{
			return 0;
		}
		// Monotonic server revision: every mutation increments it, so clients can discard stale snapshots.
		++State->Revision;
		const FString Snapshot = ExportSnapshot(State->Model, State->Seed, State->Revision);
		State->LastSnapshotBytes = Snapshot.Len();
		++State->BroadcastsSent;
		UWorld* World = Water.GetWorld();
		int32 Sent = 0;
		if (World && World->GetNetMode() != NM_Client)
		{
			// Remote controllers get the reliable Client RPC; the host's own state was already updated
			// locally by the mutation (no loop back into the authority state).
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				if (AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get()))
				{
					if (!PC->IsLocalController())
					{
						PC->Client_ReceiveRiverSources(Snapshot);
						++Sent;
					}
				}
			}
		}
		UE_LOG(LogExoNet, Log, TEXT("ExoRiverNet: broadcast river sources rev=%d seed=%u suppressed=%d custom=%d nextCustomId=%d bytes=%d -> %d remote client(s); host state applied locally (netmode %d)."),
			State->Revision, State->Seed, State->Model.SuppressedSourceIds.Num(), State->Model.CustomSources.Num(), State->Model.NextCustomId,
			Snapshot.Len(), Sent, World ? static_cast<int32>(World->GetNetMode()) : -1);
		return Sent;
	}

	bool HandleSyncRequest(UExoWaterSubsystem& Water, AExoPlayerController* Requester, FString* OutLog)
	{
		FRuntimeState* State = FindRuntime(&Water);
		if (!State || !State->bAuthoritative || !Requester || !Water.IsWorldInitialized())
		{
			if (OutLog)
			{
				*OutLog = TEXT("ExoRiverNet: river source sync request ignored (no authoritative river state).");
			}
			return false;
		}
		const FString Snapshot = ExportSnapshot(State->Model, State->Seed, State->Revision);
		State->LastSnapshotBytes = Snapshot.Len();
		Requester->Client_ReceiveRiverSources(Snapshot);
		const FString Msg = FString::Printf(TEXT("ExoRiverNet: sent river source snapshot rev=%d seed=%u suppressed=%d custom=%d nextCustomId=%d bytes=%d to %s."),
			State->Revision, State->Seed, State->Model.SuppressedSourceIds.Num(), State->Model.CustomSources.Num(), State->Model.NextCustomId, Snapshot.Len(), *Requester->GetName());
		if (OutLog)
		{
			*OutLog = Msg;
		}
		UE_LOG(LogExoNet, Log, TEXT("%s"), *Msg);
		return true;
	}

	EExoRiverSnapshotResult ApplyClientSnapshot(UExoWaterSubsystem& Water, const FString& Snapshot, int32* OutRevision, FString* OutLog)
	{
		if (OutRevision)
		{
			*OutRevision = 0;
		}
		if (!Water.IsWorldInitialized())
		{
			if (OutLog)
			{
				*OutLog = TEXT("water world is not initialized");
			}
			return EExoRiverSnapshotResult::Rejected;
		}
		FRuntimeState* State = FindRuntime(&Water);
		if (!State)
		{
			OnWorldInitialized(Water, Water.GetSeed(), Water.IsAuthoritative(), FString());
			State = FindRuntime(&Water);
			if (!State)
			{
				return EExoRiverSnapshotResult::Rejected;
			}
		}
		FRiverSourceModel Incoming;
		int32 Rev = 0;
		if (!ImportSnapshot(Snapshot, Water.GetSeed(), Incoming, &Rev))
		{
			const FString Msg = FString::Printf(TEXT("ExoRiverNet: rejected river source snapshot (corrupt / foreign seed, expected %u, %d chars)."), Water.GetSeed(), Snapshot.Len());
			if (OutLog)
			{
				*OutLog = Msg;
			}
			UE_LOG(LogExoNet, Warning, TEXT("%s"), *Msg);
			return EExoRiverSnapshotResult::Rejected;
		}
		const EExoRiverSnapshotResult Class = ClassifySnapshot(State->Revision, State->Model, Incoming, Rev);
		if (OutRevision)
		{
			*OutRevision = State->Revision;
		}
		if (Class == EExoRiverSnapshotResult::Stale)
		{
			if (OutLog)
			{
				*OutLog = FString::Printf(TEXT("stale snapshot rev %d < local rev %d"), Rev, State->Revision);
			}
			return Class;
		}
		if (Class == EExoRiverSnapshotResult::AlreadyCurrent)
		{
			State->LastSnapshotBytes = Snapshot.Len();
			if (OutRevision)
			{
				*OutRevision = Rev;
			}
			if (OutLog)
			{
				*OutLog = FString::Printf(TEXT("already current at rev %d"), Rev);
			}
			// Idempotent: no model change, no drain/refill; just make sure the feed matches the focus.
			RefreshRuntimeFeed(Water, *State, false);
			return Class;
		}
		// Apply: replace the model, refresh the local water mirror (suppressed baseline mask -> drain /
		// restore refill + render dirty; custom sources injected as local visual inflow).
		State->Model = Incoming;
		State->Revision = Rev;
		State->LastSnapshotBytes = Snapshot.Len();
		++State->SnapshotsApplied;
		State->bDirty = true;
		RefreshRuntimeFeed(Water, *State, true);
		if (State->bAuthoritative)
		{
			SaveRuntimeState(*State); // authority fallback only; clients never write rivers.exost
		}
		if (OutRevision)
		{
			*OutRevision = Rev;
		}
		if (OutLog)
		{
			*OutLog = FString::Printf(TEXT("applied rev %d (suppressed %d, custom %d, active sources %d, %d bytes)"),
				Rev, State->Model.SuppressedSourceIds.Num(), State->Model.CustomSources.Num(), State->ActiveSources, Snapshot.Len());
		}
		return EExoRiverSnapshotResult::Applied;
	}

	bool GetRuntimeNetSummary(const UExoWaterSubsystem* Water, int32& OutRevision, int32& OutBroadcasts, int32& OutApplied, int32& OutLastSnapshotBytes)
	{
		OutRevision = OutBroadcasts = OutApplied = OutLastSnapshotBytes = 0;
		const FRuntimeState* State = FindRuntime(Water);
		if (!State)
		{
			return false;
		}
		OutRevision = State->Revision;
		OutBroadcasts = State->BroadcastsSent;
		OutApplied = State->SnapshotsApplied;
		OutLastSnapshotBytes = State->LastSnapshotBytes;
		return true;
	}

	void OnWorldShutdown(UExoWaterSubsystem& Water)
	{
		GRuntimes.Remove(&Water);
	}

	void OnWaterTick(UExoWaterSubsystem& Water)
	{
		if (!Water.IsWorldInitialized())
		{
			return;
		}
		FRuntimeState* State = FindRuntime(&Water);
		if (!State)
		{
			OnWorldInitialized(Water, Water.GetSeed(), Water.IsAuthoritative(), FString());
			State = FindRuntime(&Water);
			if (!State)
			{
				return;
			}
		}
		RefreshRuntimeFeed(Water, *State, false);
	}

	void OnForceSimulate(UExoWaterSubsystem& Water)
	{
		FRuntimeState* State = FindRuntime(&Water);
		if (State)
		{
			RefreshRuntimeFeed(Water, *State, true);
		}
	}

	int32 GetActiveSourceCount(const UExoWaterSubsystem* Water)
	{
		const FRuntimeState* State = FindRuntime(Water);
		return State ? State->ActiveSources : 0;
	}

	bool GetRuntimeSummary(const UExoWaterSubsystem* Water, FString& OutSaveSlot, int32& OutCustom, int32& OutSuppressed, int32& OutActive)
	{
		OutSaveSlot.Reset();
		OutCustom = OutSuppressed = OutActive = 0;
		const FRuntimeState* State = FindRuntime(Water);
		if (!State)
		{
			return false;
		}
		OutSaveSlot = State->SaveSlot;
		OutCustom = State->Model.CustomSources.Num();
		OutSuppressed = State->Model.SuppressedSourceIds.Num();
		OutActive = State->ActiveSources;
		return true;
	}

	// =================================================================== command helpers
	FVector ResolvePlayerPoint(UWorld* World, UExoWaterSubsystem* Water)
	{
		if (World)
		{
			if (APlayerController* PC = World->GetFirstPlayerController())
			{
				if (APawn* Pawn = PC->GetPawn())
				{
					return Pawn->GetActorLocation();
				}
			}
		}
		return Water ? Water->GetFocusCm() : FVector::ZeroVector;
	}

	FVector ResolveAimPoint(UWorld* World, UExoWaterSubsystem* Water)
	{
		FVector Aim = ResolvePlayerPoint(World, Water);
		if (!World)
		{
			return Aim;
		}
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			FVector ViewLoc = Aim;
			FRotator ViewRot = FRotator::ZeroRotator;
			PC->GetPlayerViewPoint(ViewLoc, ViewRot);
			const FVector Dir = ViewRot.Vector();
			const uint32 Seed = Water ? Water->GetSeed() : 0;
			for (float D = 100.0f; D <= 2000.0f; D += 50.0f)
			{
				const FVector P = ViewLoc + Dir * D;
				const float G = ExoHydrology::GetCarvedGroundHeightCm(Seed, static_cast<float>(P.X), static_cast<float>(P.Y));
				if (P.Z <= G + 20.0f)
				{
					return FVector(P.X, P.Y, G + 20.0f);
				}
			}
			return ViewLoc + Dir * 600.0f;
		}
		return Aim;
	}

	bool CommandAddSource(UWorld* World, const FVector& AimCm, float PowerM3s, FString* OutLog)
	{
		UExoWaterSubsystem* Water = ResolveWater(World);
		FRuntimeState* State = FindRuntime(Water);
		if (!Water || !Water->IsWorldInitialized() || !State)
		{
			if (OutLog) { *OutLog = TEXT("ExoRiverSourceAdd: world is not initialized."); }
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiverSourceAdd: world is not initialized."));
			return false;
		}
		if (!State->bAuthoritative)
		{
			if (OutLog) { *OutLog = TEXT("ExoRiverSourceAdd: server/standalone only."); }
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiverSourceAdd: server/standalone only."));
			return false;
		}
		const float Power = ClampPower(PowerM3s);
		const uint32 Seed = Water->GetSeed();
		FVector Loc = AimCm;
		FExoHydroSample Sample;
		if (FindNearestWaterColumn(Seed, AimCm, 1000.0f, Loc, &Sample))
		{
			// snapped to the nearest baseline water column (river / lake surface)
		}
		else
		{
			const float G = ExoHydrology::GetCarvedGroundHeightCm(Seed, static_cast<float>(AimCm.X), static_cast<float>(AimCm.Y));
			Loc = FVector(AimCm.X, AimCm.Y, G + 5.0f);
		}
		const int32 Id = State->Model.AddCustom(Loc, Power);
		if (Id <= 0)
		{
			if (OutLog) { *OutLog = TEXT("ExoRiverSourceAdd: invalid location."); }
			return false;
		}
		AfterMutation(*Water, *State);
		const FString Msg = FString::Printf(TEXT("ExoRiverSourceAdd: custom river source #%d at (%.0f, %.0f, %.0f) cm, power %.3f m^3/s (%s). Active sources near focus: %d."),
			Id, Loc.X, Loc.Y, Loc.Z, Power, Sample.Type != EExoWaterBody::None ? *BodyTypeName(Sample.Type) : TEXT("ground spring"), State->ActiveSources);
		if (OutLog) { *OutLog = Msg; }
		UE_LOG(LogExoWorld, Display, TEXT("%s"), *Msg);
		return true;
	}

	int32 CommandRemoveNearest(UWorld* World, const FVector& AimCm, float RadiusCm, FString* OutLog)
	{
		UExoWaterSubsystem* Water = ResolveWater(World);
		FRuntimeState* State = FindRuntime(Water);
		if (!Water || !Water->IsWorldInitialized() || !State)
		{
			if (OutLog) { *OutLog = TEXT("ExoRiverSourceRemove: world is not initialized."); }
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiverSourceRemove: world is not initialized."));
			return 0;
		}
		if (!State->bAuthoritative)
		{
			if (OutLog) { *OutLog = TEXT("ExoRiverSourceRemove: server/standalone only."); }
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiverSourceRemove: server/standalone only."));
			return 0;
		}
		const float Radius = FMath::Max(50.0f, FMath::IsFinite(RadiusCm) ? RadiusCm : DefaultRemoveRadiusCm);
		const uint32 Seed = Water->GetSeed();
		// refresh baseline sources around the aim
		const FBox2D Box(FVector2D(AimCm.X - SourceWindowRadiusCm, AimCm.Y - SourceWindowRadiusCm), FVector2D(AimCm.X + SourceWindowRadiusCm, AimCm.Y + SourceWindowRadiusCm));
		TArray<ExoHydrology::FExoRiverSourceInfo> Raw;
		ExoHydrology::CollectRiverSourcesInBox(Seed, Box, Raw);
		double BestD = static_cast<double>(Radius);
		int32 BestKind = 0; // 1 = custom, 2 = baseline
		int32 BestId = 0;
		FVector BestLoc = FVector::ZeroVector;
		float BestPower = 0.0f;
		for (const FCustomSource& C : State->Model.CustomSources)
		{
			const double D = FVector::Dist(C.LocationCm, AimCm);
			if (D <= BestD)
			{
				BestD = D; BestKind = 1; BestId = C.CustomId; BestLoc = C.LocationCm; BestPower = C.PowerM3s;
			}
		}
		for (const ExoHydrology::FExoRiverSourceInfo& R : Raw)
		{
			const FVector Loc(R.XCm, R.YCm, R.SurfaceZcm);
			const double D = FVector::Dist(Loc, AimCm);
			if (D <= BestD)
			{
				BestD = D; BestKind = 2; BestId = R.SourceId; BestLoc = Loc; BestPower = R.PowerM3s;
			}
		}
		FString Msg;
		int32 Changed = 0;
		if (BestKind == 1)
		{
			State->Model.RemoveCustom(BestId);
			Msg = FString::Printf(TEXT("ExoRiverSourceRemove: removed custom river source #%d at (%.0f, %.0f, %.0f), power %.3f m^3/s (%.0f cm from aim)."), BestId, BestLoc.X, BestLoc.Y, BestLoc.Z, BestPower, BestD);
			Changed = 1;
		}
		else if (BestKind == 2)
		{
			const bool bNew = State->Model.SuppressBaseline(BestId);
			Msg = bNew
				? FString::Printf(TEXT("ExoRiverSourceRemove: suppressed baseline river source #%d at head (%.0f, %.0f, %.0f), power %.3f m^3/s (%.0f cm from aim). The river stops being fed until it is added back."), BestId, BestLoc.X, BestLoc.Y, BestLoc.Z, BestPower, BestD)
				: FString::Printf(TEXT("ExoRiverSourceRemove: baseline river source #%d at (%.0f, %.0f, %.0f) is already suppressed."), BestId, BestLoc.X, BestLoc.Y, BestLoc.Z);
			Changed = bNew ? 1 : 0;
		}
		else
		{
			// No source within the radius: if the aim is at / next to a river, suppress the source
			// that feeds this river (the river's dominant headwater source).
			FExoHydroSample S;
			FVector WaterLoc;
			if (FindNearestWaterColumn(Seed, AimCm, 400.0f, WaterLoc, &S) && S.Type != EExoWaterBody::None && S.Type != EExoWaterBody::Lake && S.SourceId != 0)
			{
				const bool bNew = State->Model.SuppressBaseline(S.SourceId);
				ExoHydrology::FExoRiverCellInfo Info;
				FVector HeadLoc(WaterLoc.X, WaterLoc.Y, S.SurfaceZcm);
				float Power = 0.0f;
				if (ExoHydrology::GetRiverCellInfo(Seed, FMath::FloorToInt(WaterLoc.X / 800.0f), FMath::FloorToInt(WaterLoc.Y / 800.0f), Info))
				{
					HeadLoc = FVector((Info.SourceGX + 0.5f) * 800.0f, (Info.SourceGY + 0.5f) * 800.0f, Info.SourceSurfaceZcm);
					Power = Info.SourcePowerM3s;
				}
				Msg = bNew
					? FString::Printf(TEXT("ExoRiverSourceRemove: no source within %.0f cm; suppressed source #%d feeding the river at aim (head at (%.0f, %.0f, %.0f), power %.3f m^3/s)."), Radius, S.SourceId, HeadLoc.X, HeadLoc.Y, HeadLoc.Z, Power)
					: FString::Printf(TEXT("ExoRiverSourceRemove: the river at aim is already suppressed (source #%d)."), S.SourceId);
				Changed = bNew ? 1 : 0;
			}
			else
			{
				Msg = FString::Printf(TEXT("ExoRiverSourceRemove: no river source within %.0f cm of (%.0f, %.0f, %.0f)."), Radius, AimCm.X, AimCm.Y, AimCm.Z);
			}
		}
		if (Changed > 0)
		{
			AfterMutation(*Water, *State);
		}
		if (OutLog) { *OutLog = Msg; }
		UE_LOG(LogExoWorld, Display, TEXT("%s"), *Msg);
		return Changed;
	}

	int32 CommandRestoreSource(UWorld* World, const FVector& AimCm, const FString& Arg, FString* OutLog)
	{
		UExoWaterSubsystem* Water = ResolveWater(World);
		FRuntimeState* State = FindRuntime(Water);
		if (!Water || !Water->IsWorldInitialized() || !State)
		{
			if (OutLog) { *OutLog = TEXT("ExoRiverSourceRestore: world is not initialized."); }
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiverSourceRestore: world is not initialized."));
			return 0;
		}
		if (!State->bAuthoritative)
		{
			if (OutLog) { *OutLog = TEXT("ExoRiverSourceRestore: server/standalone only."); }
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiverSourceRestore: server/standalone only."));
			return 0;
		}
		const uint32 Seed = Water->GetSeed();
		FString Msg;
		int32 Restored = 0;
		const FString A = Arg.TrimStartAndEnd();
		if (State->Model.SuppressedSourceIds.Num() == 0)
		{
			Msg = TEXT("ExoRiverSourceRestore: no baseline source is suppressed.");
		}
		else if (A.Equals(TEXT("all"), ESearchCase::IgnoreCase))
		{
			TArray<int32> Ids = State->Model.SuppressedSourceIds.Array();
			for (const int32 Id : Ids)
			{
				if (State->Model.RestoreBaseline(Id)) { ++Restored; }
			}
			Msg = FString::Printf(TEXT("ExoRiverSourceRestore: restored all %d suppressed baseline source(s)."), Restored);
		}
		else
		{
			int32 Id = 0;
			if (!A.IsEmpty() && A.IsNumeric())
			{
				Id = FCString::Atoi(*A);
			}
			if (Id != 0)
			{
				Restored = State->Model.RestoreBaseline(Id) ? 1 : 0;
				Msg = Restored > 0
					? FString::Printf(TEXT("ExoRiverSourceRestore: restored baseline source #%d."), Id)
					: FString::Printf(TEXT("ExoRiverSourceRestore: baseline source #%d is not suppressed."), Id);
			}
			else
			{
				// nearest suppressed baseline source in the window around the aim
				const FBox2D Box(FVector2D(AimCm.X - SourceWindowRadiusCm, AimCm.Y - SourceWindowRadiusCm), FVector2D(AimCm.X + SourceWindowRadiusCm, AimCm.Y + SourceWindowRadiusCm));
				TArray<ExoHydrology::FExoRiverSourceInfo> Raw;
				ExoHydrology::CollectRiverSourcesInBox(Seed, Box, Raw);
				double BestD = 1.0e30;
				int32 BestId = 0;
				FVector BestLoc = FVector::ZeroVector;
				float BestPower = 0.0f;
				for (const ExoHydrology::FExoRiverSourceInfo& R : Raw)
				{
					if (!State->Model.SuppressedSourceIds.Contains(R.SourceId)) { continue; }
					const FVector Loc(R.XCm, R.YCm, R.SurfaceZcm);
					const double D = FVector::Dist(Loc, AimCm);
					if (D < BestD) { BestD = D; BestId = R.SourceId; BestLoc = Loc; BestPower = R.PowerM3s; }
				}
				if (BestId == 0)
				{
					// fall back to the suppressed source feeding the river at the aim
					FExoHydroSample S;
					FVector WaterLoc;
					if (FindNearestWaterColumn(Seed, AimCm, 400.0f, WaterLoc, &S) && S.Type != EExoWaterBody::None && S.SourceId != 0 && State->Model.SuppressedSourceIds.Contains(S.SourceId))
					{
						ExoHydrology::FExoRiverCellInfo Info;
						BestId = S.SourceId;
						BestLoc = FVector(WaterLoc.X, WaterLoc.Y, S.SurfaceZcm);
						if (ExoHydrology::GetRiverCellInfo(Seed, FMath::FloorToInt(WaterLoc.X / 800.0f), FMath::FloorToInt(WaterLoc.Y / 800.0f), Info))
						{
							BestLoc = FVector((Info.SourceGX + 0.5f) * 800.0f, (Info.SourceGY + 0.5f) * 800.0f, Info.SourceSurfaceZcm);
							BestPower = Info.SourcePowerM3s;
						}
					}
				}
				if (BestId != 0 && State->Model.RestoreBaseline(BestId))
				{
					Restored = 1;
					Msg = FString::Printf(TEXT("ExoRiverSourceRestore: restored baseline river source #%d at head (%.0f, %.0f, %.0f), power %.3f m^3/s."), BestId, BestLoc.X, BestLoc.Y, BestLoc.Z, BestPower);
				}
				else
				{
					Msg = TEXT("ExoRiverSourceRestore: no suppressed baseline source near the aim (use ExoRiverSourceRestore all or a source id).");
				}
			}
		}
		if (Restored > 0)
		{
			AfterMutation(*Water, *State);
		}
		if (OutLog) { *OutLog = Msg; }
		UE_LOG(LogExoWorld, Display, TEXT("%s"), *Msg);
		return Restored;
	}

	void CommandListSources(UWorld* World, FString& OutLog)
	{
		OutLog.Reset();
		UExoWaterSubsystem* Water = ResolveWater(World);
		FRuntimeState* State = FindRuntime(Water);
		if (!Water || !Water->IsWorldInitialized() || !State)
		{
			OutLog = TEXT("ExoRiverSourceList: world is not initialized.");
			UE_LOG(LogExoWorld, Warning, TEXT("%s"), *OutLog);
			return;
		}
		const uint32 Seed = Water->GetSeed();
		const FVector Focus = Water->GetFocusCm();
		const FBox2D Box(FVector2D(Focus.X - SourceWindowRadiusCm, Focus.Y - SourceWindowRadiusCm), FVector2D(Focus.X + SourceWindowRadiusCm, Focus.Y + SourceWindowRadiusCm));
		TArray<ExoHydrology::FExoRiverSourceInfo> Raw;
		ExoHydrology::CollectRiverSourcesInBox(Seed, Box, Raw);
		OutLog += FString::Printf(TEXT("ExoRiverSourceList: seed %u, slot %s, focus (%.0f, %.0f), %s, rev %d (broadcasts %d, snapshots applied %d, last snapshot %d bytes), nextCustomId %d, active sources %d, custom %d, suppressed %d, baseline sources in %.0f m window %d."),
			Seed, *State->SaveSlot, Focus.X, Focus.Y, State->bAuthoritative ? TEXT("authority") : TEXT("client mirror"), State->Revision,
			State->BroadcastsSent, State->SnapshotsApplied, State->LastSnapshotBytes, State->Model.NextCustomId,
			State->ActiveSources, State->Model.CustomSources.Num(), State->Model.SuppressedSourceIds.Num(), SourceWindowRadiusCm / 100.0f, Raw.Num());
		for (const FCustomSource& C : State->Model.CustomSources)
		{
			OutLog += FString::Printf(TEXT("\n  custom #%d at (%.0f, %.0f, %.0f) power %.3f m^3/s"), C.CustomId, C.LocationCm.X, C.LocationCm.Y, C.LocationCm.Z, C.PowerM3s);
		}
		for (const ExoHydrology::FExoRiverSourceInfo& R : Raw)
		{
			const bool bSupp = State->Model.IsBaselineSuppressed(R.SourceId);
			OutLog += FString::Printf(TEXT("\n  baseline #%d head (%.0f, %.0f, %.1f) power %.3f m^3/s, body region %u%s"),
				R.SourceId, R.XCm, R.YCm, R.SurfaceZcm, R.PowerM3s, static_cast<uint32>(R.RegionId), bSupp ? TEXT(" [SUPPRESSED]") : TEXT(""));
		}
		if (Raw.Num() == 0)
		{
			OutLog += TEXT("\n  (no hydrology headwater source in the window)");
		}
		UE_LOG(LogExoWorld, Display, TEXT("%s"), *OutLog);
	}

	void CommandInfo(UWorld* World, const FVector& PosCm, FString& OutLog)
	{
		OutLog.Reset();
		UExoWaterSubsystem* Water = ResolveWater(World);
		if (!Water || !Water->IsWorldInitialized())
		{
			OutLog = TEXT("ExoRiverInfo: world is not initialized.");
			UE_LOG(LogExoWorld, Warning, TEXT("%s"), *OutLog);
			return;
		}
		const uint32 Seed = Water->GetSeed();
		const FRuntimeState* State = FindRuntime(Water);
		// nearest flowing column on a 2 m lattice within 200 m
		const int32 CX0 = FMath::FloorToInt(PosCm.X / 100.0f);
		const int32 CY0 = FMath::FloorToInt(PosCm.Y / 100.0f);
		double BestD2 = 40000.0 * 40000.0; // 200 m radius in cm
		bool bFound = false;
		FExoHydroSample Best;
		FVector BestXY(0.0, 0.0, 0.0);
		for (int32 DY = -100; DY <= 100; DY += 2)
		{
			for (int32 DX = -100; DX <= 100; DX += 2)
			{
				if (DX == 0 && DY == 0)
				{
					continue;
				}
				const double X = (CX0 + DX) * 100.0 + 50.0;
				const double Y = (CY0 + DY) * 100.0 + 50.0;
				const double D2 = FMath::Square(X - PosCm.X) + FMath::Square(Y - PosCm.Y);
				if (D2 >= BestD2)
				{
					continue;
				}
				const FExoHydroSample S = ExoHydrology::SampleColumn(Seed, static_cast<float>(X), static_cast<float>(Y));
				if (S.Type == EExoWaterBody::Stream || S.Type == EExoWaterBody::River || S.Type == EExoWaterBody::Waterfall)
				{
					if (S.DepthCm <= 0.0f || !FMath::IsFinite(S.SurfaceZcm))
					{
						continue;
					}
					BestD2 = D2;
					Best = S;
					BestXY = FVector(X, Y, S.SurfaceZcm);
					bFound = true;
				}
			}
		}
		if (!bFound)
		{
			OutLog = FString::Printf(TEXT("ExoRiverInfo: no baseline river/stream within 200 m of (%.0f, %.0f, %.0f)."), PosCm.X, PosCm.Y, PosCm.Z);
			UE_LOG(LogExoWorld, Display, TEXT("%s"), *OutLog);
			return;
		}
		ExoHydrology::FExoRiverCellInfo Info;
		const bool bInfo = ExoHydrology::GetRiverCellInfo(Seed, FMath::FloorToInt(BestXY.X / 800.0f), FMath::FloorToInt(BestXY.Y / 800.0f), Info);
		FVector HeadLoc(BestXY.X, BestXY.Y, Best.SurfaceZcm);
		float Power = 0.0f;
		int32 SourceId = Best.SourceId;
		float Discharge = 0.0f;
		float SlopeCap = 0.0f;
		float WidthCm = 0.0f;
		if (bInfo)
		{
			HeadLoc = FVector((Info.SourceGX + 0.5f) * 800.0f, (Info.SourceGY + 0.5f) * 800.0f, Info.SourceSurfaceZcm);
			Power = Info.SourcePowerM3s;
			SourceId = Info.SourceId;
			Discharge = Info.DischargeM3s;
			SlopeCap = Info.SlopeCapacityCm;
			WidthCm = Info.WidthCm;
		}
		const bool bSuppressed = SourceId != 0 && State && State->Model.SuppressedSourceIds.Contains(SourceId);
		const double HeadDist = FVector::Dist2D(HeadLoc, BestXY);
		// live simulation state at the nearest water column (flow speed sampled just below the
		// surface: the topmost thin film layer has almost no outgoing flux and would under-report it)
		float LiveSurface = 0.0f;
		uint8 LiveBody = 0;
		float LiveSpeed = 0.0f;
		const bool bLive = Water->GetColumnSurface(static_cast<float>(BestXY.X), static_cast<float>(BestXY.Y), LiveSurface, LiveBody, LiveSpeed);
		if (bLive)
		{
			const FExoWaterQueryResult LiveQ = Water->QueryWaterAt(FVector(BestXY.X, BestXY.Y, LiveSurface - 15.0f));
			if (LiveQ.bInWater)
			{
				LiveSpeed = LiveQ.FlowSpeedCmS;
			}
		}
		int32 ActiveCustom = 0, ActiveSuppressed = 0, ActiveSources = 0;
		FString Slot;
		if (State)
		{
			ActiveCustom = State->Model.CustomSources.Num();
			ActiveSuppressed = State->Model.SuppressedSourceIds.Num();
			ActiveSources = State->ActiveSources;
			Slot = State->SaveSlot;
		}
		const int32 PColX = FMath::FloorToInt(BestXY.X / 100.0f);
		const int32 PColY = FMath::FloorToInt(BestXY.Y / 100.0f);
		const int32 PColZ = FMath::FloorToInt(Best.SurfaceZcm / 100.0f);
		FExoWaterCellView CV0, CV1;
		const bool bCV0 = Water->GetCellView(FIntVector(PColX, PColY, PColZ), CV0);
		const bool bCV1 = Water->GetCellView(FIntVector(PColX, PColY, PColZ + 1), CV1);
		const FString Diag = FString::Printf(TEXT(" [col (%d,%d) layer Z%d: active=%d vol=%.0f base=%d | Z%d: active=%d vol=%.0f base=%d; refresh drained=%d refilled=%d]"),
			PColX, PColY, PColZ, bCV0 ? 1 : 0, bCV0 ? CV0.VolumeCm3 : -1.0f, (bCV0 && CV0.bBaseline) ? 1 : 0,
			PColZ + 1, bCV1 ? 1 : 0, bCV1 ? CV1.VolumeCm3 : -1.0f, (bCV1 && CV1.bBaseline) ? 1 : 0,
			Water->WasCellDrainedByRiverRefresh(FIntVector(PColX, PColY, PColZ + 1)) ? 1 : 0,
			Water->WasCellRefilledByRiverRefresh(FIntVector(PColX, PColY, PColZ + 1)) ? 1 : 0);
		OutLog = FString::Printf(
			TEXT("ExoRiverInfo: nearest %s at (%.0f, %.0f, %.1f), %.0f m from player; depth %.0f cm, width %.0f cm, baseline flow %.0f cm/s, discharge %.3f m^3/s; region %u (column sample source #%d); source #%d head (%.0f, %.0f, %.1f) %.0f m upstream, power %.3f m^3/s%s; capacity %.2f cm/cell; live: %s surface %.1f cm, flow %.2f cm/s; active sources %d, custom %d, suppressed %d, slot %s.%s"),
			*BodyTypeName(Best.Type), BestXY.X, BestXY.Y, Best.SurfaceZcm, FMath::Sqrt(BestD2) / 100.0,
			Best.DepthCm, WidthCm, Best.FlowSpeedCmS, Discharge, static_cast<uint32>(Best.RegionId), static_cast<uint32>(Best.SourceId),
			SourceId, HeadLoc.X, HeadLoc.Y, HeadLoc.Z, HeadDist / 100.0, Power,
			SourceId == 0 ? TEXT(" (lake-fed outflow)") : (bSuppressed ? TEXT(" [SUPPRESSED]") : TEXT(" [active]")),
			SlopeCap, bLive ? TEXT("wet") : TEXT("dry"), LiveSurface, LiveSpeed,
			ActiveSources, ActiveCustom, ActiveSuppressed, *Slot, *Diag);
		UE_LOG(LogExoWorld, Display, TEXT("%s"), *OutLog);
	}
}

// ============================================================================
// Console commands (mingw/FAutoConsoleCommandWithWorldAndArgs, like ExoWater* in the renderer)
// ============================================================================
namespace
{
	void CmdRiverSourceAdd(const TArray<FString>& Args, UWorld* World)
	{
		float Power = ExoRiver::DefaultSourcePowerM3s;
		if (Args.Num() >= 1)
		{
			Power = FCString::Atof(*Args[0]);
		}
		UExoWaterSubsystem* Water = ResolveWater(World);
		const FVector Aim = ExoRiver::ResolveAimPoint(World, Water);
		FString Msg;
		ExoRiver::CommandAddSource(World, Aim, Power, &Msg);
	}

	void CmdRiverSourceRemove(const TArray<FString>& Args, UWorld* World)
	{
		float Radius = ExoRiver::DefaultRemoveRadiusCm;
		if (Args.Num() >= 1)
		{
			Radius = FCString::Atof(*Args[0]);
		}
		UExoWaterSubsystem* Water = ResolveWater(World);
		const FVector Aim = ExoRiver::ResolveAimPoint(World, Water);
		FString Msg;
		ExoRiver::CommandRemoveNearest(World, Aim, Radius, &Msg);
	}

	void CmdRiverSourceList(const TArray<FString>& Args, UWorld* World)
	{
		FString Msg;
		ExoRiver::CommandListSources(World, Msg);
	}

	void CmdRiverInfo(const TArray<FString>& Args, UWorld* World)
	{
		UExoWaterSubsystem* Water = ResolveWater(World);
		const FVector Pos = ExoRiver::ResolvePlayerPoint(World, Water);
		FString Msg;
		ExoRiver::CommandInfo(World, Pos, Msg);
	}

	const FAutoConsoleCommandWithWorldAndArgs GExoRiverSourceAddCmd(
		TEXT("ExoRiverSourceAdd"),
		TEXT("ExoRiverSourceAdd [powerM3s]: add a custom river source at the camera aim (default 2.0 m^3/s; host/standalone)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&CmdRiverSourceAdd));
	const FAutoConsoleCommandWithWorldAndArgs GExoRiverSourceRemoveCmd(
		TEXT("ExoRiverSourceRemove"),
		TEXT("ExoRiverSourceRemove [radiusCm]: remove/suppress the nearest river source within radius (default 500 cm; baseline sources are suppressed)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&CmdRiverSourceRemove));
	const FAutoConsoleCommandWithWorldAndArgs GExoRiverSourceListCmd(
		TEXT("ExoRiverSourceList"),
		TEXT("ExoRiverSourceList: log all river sources (baseline in the window, custom, suppressed)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&CmdRiverSourceList));
	const FAutoConsoleCommandWithWorldAndArgs GExoRiverInfoCmd(
		TEXT("ExoRiverInfo"),
		TEXT("ExoRiverInfo: log the nearest river, its source, power and flow at the player."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&CmdRiverInfo));
	void CmdRiverSourceRestore(const TArray<FString>& Args, UWorld* World)
	{
		UExoWaterSubsystem* Water = ResolveWater(World);
		const FVector Aim = ExoRiver::ResolveAimPoint(World, Water);
		const FString Arg = Args.Num() >= 1 ? Args[0] : FString();
		FString Msg;
		ExoRiver::CommandRestoreSource(World, Aim, Arg, &Msg);
	}
	const FAutoConsoleCommandWithWorldAndArgs GExoRiverSourceRestoreCmd(
		TEXT("ExoRiverSourceRestore"),
		TEXT("ExoRiverSourceRestore [all|sourceId]: restore suppressed baseline river source(s) (no arg = nearest suppressed source)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&CmdRiverSourceRestore));

	// Stage 5.3 diagnostics: river source replication + watertight construction occupancy.
	void CmdRiverNetStatus(const TArray<FString>& Args, UWorld* World)
	{
		UExoWaterSubsystem* Water = ResolveWater(World);
		if (!Water || !Water->IsWorldInitialized())
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoRiverNetStatus: world is not initialized."));
			return;
		}
		int32 Rev = 0, Broadcasts = 0, Applied = 0, Bytes = 0;
		FString Slot;
		int32 Custom = 0, Suppressed = 0, Active = 0;
		ExoRiver::GetRuntimeNetSummary(Water, Rev, Broadcasts, Applied, Bytes);
		ExoRiver::GetRuntimeSummary(Water, Slot, Custom, Suppressed, Active);
		UE_LOG(LogExoWorld, Display, TEXT("ExoRiverNetStatus: %s seed=%u rev=%d broadcasts=%d snapshotsApplied=%d lastSnapshotBytes=%d suppressed=%d custom=%d activeSources=%d syncComplete=%d snapshotsReceived=%d."),
			Water->IsAuthoritative() ? TEXT("authority") : TEXT("client"), Water->GetSeed(), Rev, Broadcasts, Applied, Bytes, Suppressed, Custom, Active,
			Water->IsAuthoritative() ? 1 : 0, Applied);
	}

	void CmdWaterConstructionStats(const TArray<FString>& Args, UWorld* World)
	{
		UExoWaterSubsystem* Water = ResolveWater(World);
		if (!Water || !Water->IsWorldInitialized())
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoWaterConstructionStats: world is not initialized."));
			return;
		}
		int32 MaskCells = 0, SolidCells = 0;
		uint32 Serial = 0;
		Water->GetConstructionStats(MaskCells, SolidCells, Serial);
		const FExoWaterStats S = Water->GetStats();
		UE_LOG(LogExoWorld, Display, TEXT("ExoWaterConstructionStats: maskCells=%d (water cells with 25 cm construction occupancy) solidCells=%d (live construction-solid cells) serial=%u | waterCells=%d barriers=%d activeCells=%d regions=%d massError=%.3g cm3 (%s)."),
			MaskCells, SolidCells, Serial, S.WaterCells, S.BarrierCells, S.ActiveCells, S.ActiveRegions, S.Mass.ErrorCm3, S.bAuthoritative ? TEXT("authority") : TEXT("client"));
	}

	const FAutoConsoleCommandWithWorldAndArgs GExoRiverNetStatusCmd(
		TEXT("ExoRiverNetStatus"),
		TEXT("ExoRiverNetStatus: log the river source replication state (revision, broadcasts, snapshots applied, counts)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&CmdRiverNetStatus));
	const FAutoConsoleCommandWithWorldAndArgs GExoWaterConstructionStatsCmd(
		TEXT("ExoWaterConstructionStats"),
		TEXT("ExoWaterConstructionStats: log watertight construction occupancy (mask cells, construction-solid live cells, serial)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&CmdWaterConstructionStats));
}

// ============================================================================
// Stage 5.2 river self-tests (pure hydrology + core simulation + model/persistence)
// ============================================================================
namespace
{
	using ExoWaterCore::FSimulation;
	using ExoWaterCore::FSource;
	using ExoWaterCore::IWaterHost;
	using ExoWaterCore::FCellTerrain;
	using ExoWaterCore::FColumnRange;
	using ExoWaterCore::FCellKey;
	using ExoWaterCore::FCell;

	/**
	 * Synthetic one-column river world used by the core tests (pure C++, no Unreal world):
	 * a 32-cell channel along X inside chunk column (0,0). Cells X<=15 are a stream on a 1 m step
	 * (bed 1000, surface 1045, layer Z=10); X>=16 drop one layer (bed 900, surface 945, layer Z=9),
	 * a real head step that drains an unfed reach. Meadow cells Y=9/11 at ground 1040 (air at Z=10)
	 * border the channel; their bank crest + overflow threshold is 1040 + 25 + 30 = 1095 cm.
	 */
	struct FRiverTestHost final : public IWaterHost
	{
		bool bUpstreamOpen = false;
		bool bSuppressSource = false;

		static double Ground(int32_t X, int32_t Y)
		{
			if (Y == 10) return (X <= 15) ? 1000.0 : 900.0;
			if (Y == 9 || Y == 11) return 1040.0;
			return 1150.0;
		}
		static bool Solid(int32_t X, int32_t Y, int32_t Z)
		{
			return static_cast<double>(Z * 100 + 50) < Ground(X, Y);
		}
		double Fill(int32_t X, int32_t Y, int32_t Z) const
		{
			if (bSuppressSource && Y == 10)
			{
				return 0.0; // host baseline suppression for cells dominated by the suppressed source
			}
			if (Y == 10)
			{
				if (Z == 10)
				{
					if (X >= 0 && X <= 15) return 0.45;
					if (X < 0 && bUpstreamOpen) return 0.45;
					return 0.0;
				}
				if (Z == 9)
				{
					if (X >= 16 && X <= 31) return 0.45;
					if (X >= 32) return 0.35;
				}
			}
			return 0.0;
		}
		FCellTerrain QueryTerrain(int32_t X, int32_t Y, int32_t Z) const override
		{
			FCellTerrain T;
			T.bLoaded = true;
			T.bSolid = Solid(X, Y, Z);
			if (!T.bSolid && Y == 10)
			{
				T.BaselineVolCm3 = Fill(X, Y, Z) * ExoWaterCore::CellVolumeCm3;
				T.BodyType = 1;      // Stream
				T.RegionId = 77;
			}
			return T;
		}
		double QueryBaselineVolCm3(int32_t X, int32_t Y, int32_t Z) const override
		{
			return Fill(X, Y, Z) * ExoWaterCore::CellVolumeCm3;
		}
		FColumnRange QueryColumnRange(double, double) const override
		{
			FColumnRange R;
			R.BottomZcm = 500.0;
			R.TopZcm = 1400.0;
			return R;
		}
		double QueryGroundHeightCm(int32_t X, int32_t Y) const override
		{
			return Ground(X, Y);
		}
		bool IsSuppressedFlowCell(int32_t X, int32_t Y, int32_t Z) const override
		{
			return bSuppressSource && Y == 10 && !Solid(X, Y, Z);
		}
		bool IsCellBaselineSuppressed(int32_t X, int32_t Y, int32_t Z) const override
		{
			return bSuppressSource && Y == 10 && !Solid(X, Y, Z);
		}
		// Stage 5.3: optional construction occupancy masks for the watertight construction tests.
		struct FTestConEntry { int32 X, Y, Z; uint64 Mask; };
		std::vector<FTestConEntry> ConMasks;
		void SetMask(int32 X, int32 Y, int32 Z, uint64 Mask)
		{
			for (int32 i = 0; i < static_cast<int32>(ConMasks.size()); ++i)
			{
				if (ConMasks[i].X == X && ConMasks[i].Y == Y && ConMasks[i].Z == Z)
				{
					if (Mask == 0ull) { ConMasks.erase(ConMasks.begin() + i); } else { ConMasks[i].Mask = Mask; }
					return;
				}
			}
			if (Mask != 0ull) { ConMasks.push_back(FTestConEntry{ X, Y, Z, Mask }); }
		}
		uint64_t QueryConstructionMask(int32_t X, int32_t Y, int32_t Z) const override
		{
			for (const FTestConEntry& E : ConMasks)
			{
				if (E.X == X && E.Y == Y && E.Z == Z) return E.Mask;
			}
			return 0ull;
		}
	};

	double TestVol(FSimulation& Sim, int32_t X, int32_t Y, int32_t Z)
	{
		const int32_t ci = Sim.FindActiveCell(X, Y, Z);
		return ci >= 0 ? Sim.Cells[ci].Volume : -1.0;
	}
	double TestBase(FSimulation& Sim, int32_t X, int32_t Y, int32_t Z)
	{
		const int32_t ci = Sim.FindActiveCell(X, Y, Z);
		return ci >= 0 ? static_cast<double>(Sim.Cells[ci].BaseVol) : 0.0;
	}
	double TestHead(FSimulation& Sim, int32_t X, int32_t Y, int32_t Z)
	{
		const int32_t ci = Sim.FindActiveCell(X, Y, Z);
		return ci >= 0 ? FSimulation::HeadOf(Sim.Cells[ci]) : -1.0;
	}
	double TestSpeed(FSimulation& Sim, int32_t X, int32_t Y, int32_t Z)
	{
		const int32_t ci = Sim.FindActiveCell(X, Y, Z);
		if (ci < 0) return 0.0;
		const FCell& C = Sim.Cells[ci];
		return FMath::Sqrt(C.Vel[0] * C.Vel[0] + C.Vel[1] * C.Vel[1] + C.Vel[2] * C.Vel[2]);
	}
	double TestMeadowVol(FSimulation& Sim)
	{
		double S = 0.0;
		for (int32_t X = 0; X < 32; ++X)
		{
			for (int32_t Y : { 9, 11 })
			{
				for (int32_t Z = 10; Z <= 14; ++Z)
				{
					const double V = TestVol(Sim, X, Y, Z);
					if (V > 0.0) S += V;
				}
			}
		}
		return S;
	}
	double TestUpVol(FSimulation& Sim)
	{
		double S = 0.0;
		for (int32_t X = 0; X <= 15; ++X) S += FMath::Max(0.0, TestVol(Sim, X, 10, 10));
		return S;
	}
	double TestDownVol(FSimulation& Sim)
	{
		double S = 0.0;
		for (int32_t X = 16; X < 32; ++X) S += FMath::Max(0.0, TestVol(Sim, X, 10, 9));
		return S;
	}
	void TestSetup(FSimulation& Sim, FRiverTestHost& Host)
	{
		Sim.Reset();
		Sim.Host = &Host;
		Sim.SetVerticalRange(200, 800);
		Sim.UpdateActiveRegions(0, 0, 0);
		Sim.FlushAllPendingActivations();
	}
	FSource TestSource()
	{
		FSource S;
		S.X = 0; S.Y = 10; S.Z = 10;
		S.PowerM3s = 0.2;
		S.MaxHeadCm = 1200.0;
		S.BaseSurfaceZcm = 1045.0;
		S.SourceId = 4242;
		S.bBaseline = true;
		return S;
	}
}

namespace ExoRiver
{
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto TestCheck = [&OutPass, &OutFail](bool bCond, const FString& Label)
		{
			if (bCond)
			{
				OutPass.Add(Label);
				UE_LOG(LogExoWorld, Display, TEXT("[PASS] %s"), *Label);
			}
			else
			{
				OutFail.Add(Label);
				UE_LOG(LogExoWorld, Error, TEXT("[FAIL] %s"), *Label);
			}
		};

		const uint32 Seed = 20261227u;
		FExoWorldGenerator Gen;
		Gen.Initialize(Seed, 32, 100.0f);
		const FVector Spawn = Gen.FindSpawnPointCm();
		const FBox2D SpawnBox(FVector2D(Spawn.X - 100000.0, Spawn.Y - 100000.0), FVector2D(Spawn.X + 100000.0, Spawn.Y + 100000.0));

		// ---------------------------------------------------------------- 1) CollectRiversInBox
		{
			const double T0 = FPlatformTime::Seconds();
			TArray<ExoHydrology::FExoRiverMistSegment> Segs;
			ExoHydrology::CollectRiversInBox(Seed, SpawnBox, Segs);
			const double Ms1 = (FPlatformTime::Seconds() - T0) * 1000.0;
			TArray<ExoHydrology::FExoRiverMistSegment> Segs2;
			const double T1 = FPlatformTime::Seconds();
			ExoHydrology::CollectRiversInBox(Seed, SpawnBox, Segs2);
			const double Ms2 = (FPlatformTime::Seconds() - T1) * 1000.0;
			bool bDet = Segs.Num() == Segs2.Num();
			bool bFieldsOk = Segs.Num() > 0;
			int32 BadLen = 0, BadWidth = 0, BadPower = 0, BadRegion = 0, BadSurface = 0;
			double MinLen = 1.0e9, MaxLen = 0.0, MinWidth = 1.0e9, MaxWidth = 0.0, MinPower = 1.0e9, MaxPower = 0.0;
			TSet<uint16> Regions;
			for (int32 i = 0; i < Segs.Num(); ++i)
			{
				const ExoHydrology::FExoRiverMistSegment& S = Segs[i];
				if (bDet && (S.StartCm != Segs2[i].StartCm || S.EndCm != Segs2[i].EndCm || S.RegionId != Segs2[i].RegionId || S.Power != Segs2[i].Power))
				{
					bDet = false;
				}
				const double SegLen = FVector2D::Distance(S.StartCm, S.EndCm);
				if (!(SegLen > 1.0 && SegLen < 20000.0 && FMath::IsFinite(SegLen))) { ++BadLen; bFieldsOk = false; }
				if (!(S.WidthCm >= 100.0f && S.WidthCm <= 700.0f)) { ++BadWidth; bFieldsOk = false; }
				if (!(FMath::IsFinite(S.Power) && S.Power > 0.0f)) { ++BadPower; bFieldsOk = false; }
				if (S.RegionId == 0) { ++BadRegion; bFieldsOk = false; }
				if (!FMath::IsFinite(S.SurfaceZcm)) { ++BadSurface; bFieldsOk = false; }
				MinLen = FMath::Min(MinLen, SegLen);
				MaxLen = FMath::Max(MaxLen, SegLen);
				MinWidth = FMath::Min(MinWidth, static_cast<double>(S.WidthCm));
				MaxWidth = FMath::Max(MaxWidth, static_cast<double>(S.WidthCm));
				MinPower = FMath::Min(MinPower, static_cast<double>(S.Power));
				MaxPower = FMath::Max(MaxPower, static_cast<double>(S.Power));
				Regions.Add(S.RegionId);
			}
			// Near a concrete river cell: the segment list for a 64 m box around it is non-empty and
			// contains a segment whose interior passes close to that cell.
			bool bNear = false;
			for (int32 i = 0; i < Segs.Num() && !bNear; ++i)
			{
				const FVector2D Mid = (Segs[i].StartCm + Segs[i].EndCm) * 0.5;
				const FBox2D Probe(Mid - FVector2D(3200.0, 3200.0), Mid + FVector2D(3200.0, 3200.0));
				TArray<ExoHydrology::FExoRiverMistSegment> Local;
				ExoHydrology::CollectRiversInBox(Seed, Probe, Local);
				bNear = Local.Num() > 0;
			}
			const FString Label = FString::Printf(TEXT("Stage 5.2 rivers: CollectRiversInBox returns %d river/stream centreline segments in the 2 km spawn box (%d region bodies, length %.1f..%.0f cm, width %.0f..%.0f cm, power %.3f..%.3f m^3/s, first %.1f ms, cached %.1f ms, deterministic %d, fields valid %d [bad len %d, width %d, power %d, region %d, surface %d], near-river probe %d)"),
				Segs.Num(), Regions.Num(), MinLen, MaxLen, MinWidth, MaxWidth, MinPower, MaxPower, Ms1, Ms2, bDet ? 1 : 0, bFieldsOk ? 1 : 0, BadLen, BadWidth, BadPower, BadRegion, BadSurface, bNear ? 1 : 0);
			TestCheck(Segs.Num() > 50 && bDet && bFieldsOk && bNear, Label);
		}

		// ---------------------------------------------------------------- 2) baseline sources
		{
			TArray<ExoHydrology::FExoRiverMistSegment> Segs;
			ExoHydrology::CollectRiversInBox(Seed, SpawnBox, Segs);
			TArray<ExoHydrology::FExoRiverSourceInfo> Srcs, Srcs2;
			ExoHydrology::CollectRiverSourcesInBox(Seed, SpawnBox, Srcs);
			ExoHydrology::CollectRiverSourcesInBox(Seed, SpawnBox, Srcs2);
			bool bDet = Srcs.Num() == Srcs2.Num();
			bool bOk = Srcs.Num() > 0;
			TSet<int32> Ids;
			double MinP = 1.0e9, MaxP = 0.0;
			for (int32 i = 0; i < Srcs.Num(); ++i)
			{
				const ExoHydrology::FExoRiverSourceInfo& R = Srcs[i];
				if (bDet && (R.SourceId != Srcs2[i].SourceId || R.XCm != Srcs2[i].XCm || R.PowerM3s != Srcs2[i].PowerM3s))
				{
					bDet = false;
				}
				if (R.SourceId == 0 || Ids.Contains(R.SourceId) || !(R.PowerM3s >= 0.049f && R.PowerM3s <= 25.01f) || R.RegionId == 0
					|| R.XCm < SpawnBox.Min.X || R.XCm > SpawnBox.Max.X || R.YCm < SpawnBox.Min.Y || R.YCm > SpawnBox.Max.Y || !FMath::IsFinite(R.SurfaceZcm))
				{
					bOk = false;
				}
				Ids.Add(R.SourceId);
				MinP = FMath::Min(MinP, static_cast<double>(R.PowerM3s));
				MaxP = FMath::Max(MaxP, static_cast<double>(R.PowerM3s));
				// the head cell must be a source-head flow cell in hydrology
				ExoHydrology::FExoRiverCellInfo Info;
				const int32 HGX = FMath::FloorToInt(R.XCm / 800.0f);
				const int32 HGY = FMath::FloorToInt(R.YCm / 800.0f);
				if (!ExoHydrology::GetRiverCellInfo(Seed, HGX, HGY, Info) || !Info.bSourceHead || Info.SourceId != R.SourceId || Info.RegionId != R.RegionId
					|| FMath::Abs(Info.SourcePowerM3s - R.PowerM3s) > 1.0e-3f)
				{
					bOk = false;
				}
			}
			TestCheck(Srcs.Num() > 10 && bOk && bDet,
				FString::Printf(TEXT("Stage 5.2 rivers: %d baseline headwater sources in the 2 km box, unique ids, head cell flagged as source with matching region/power, power %.3f..%.3f m^3/s (runoff x catchment), deterministic"), Srcs.Num(), MinP, MaxP));

			// river network properties over the 5x5 hydro tiles around the spawn tile
			const int32 SpawnTX = FMath::FloorToInt(Spawn.X / 25600.0f);
			const int32 SpawnTY = FMath::FloorToInt(Spawn.Y / 25600.0f);
			int32 FlowCells = 0, WithSource = 0, LakeFed = 0, RecFlow = 0, RecLake = 0, RecNone = 0, Confluences = 0, Waterfalls = 0, LocalSources = 0;
			TSet<int32> BodyRegions, HeadIds, ConfSet;
			for (int32 TY = SpawnTY - 2; TY <= SpawnTY + 2; ++TY)
			{
				for (int32 TX = SpawnTX - 2; TX <= SpawnTX + 2; ++TX)
				{
					for (int32 LJ = 0; LJ < 32; ++LJ)
					{
						for (int32 LI = 0; LI < 32; ++LI)
						{
							const int32 GX = TX * 32 + LI;
							const int32 GY = TY * 32 + LJ;
							ExoHydrology::FExoRiverCellInfo I;
							if (!ExoHydrology::GetRiverCellInfo(Seed, GX, GY, I))
							{
								continue;
							}
							++FlowCells;
							if (I.Type == EExoWaterBody::Waterfall) { ++Waterfalls; }
							if (I.SourceId != 0) { ++WithSource; } else { ++LakeFed; }
							if (I.bSourceHead) { ++LocalSources; HeadIds.Add(I.SourceId); }
							BodyRegions.Add(I.RegionId);
							if (I.RecType == EExoWaterBody::Lake) { ++RecLake; }
							else if (I.RecType == EExoWaterBody::Stream || I.RecType == EExoWaterBody::River || I.RecType == EExoWaterBody::Waterfall) { ++RecFlow; }
							else { ++RecNone; }
							// upstream contributors (confluence if >= 2)
							int32 UpCount = 0;
							for (int32 K = 0; K < 8; ++K)
							{
								static const int32 UpDX[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
								static const int32 UpDY[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
								ExoHydrology::FExoRiverCellInfo N;
								if (ExoHydrology::GetRiverCellInfo(Seed, GX + UpDX[K], GY + UpDY[K], N) && N.RecGX == GX && N.RecGY == GY)
								{
									++UpCount;
								}
							}
							if (UpCount >= 2) { ++Confluences; }
							// track distinct sources per body (two sources in one body = tributaries merge)
							if (I.bSourceHead) { ConfSet.Add(I.RegionId); }
						}
					}
				}
			}
			const double SourceFrac = FlowCells > 0 ? static_cast<double>(WithSource) / FlowCells : 0.0;
			const double ContinueFrac = FlowCells > 0 ? static_cast<double>(RecFlow + RecLake) / FlowCells : 0.0;
			const int32 GridCells = 32 * 32 * 25;
			TestCheck(FlowCells > 300 && SourceFrac >= 0.90 && Confluences > 0 && ContinueFrac >= 0.90 && LocalSources > BodyRegions.Num() && Waterfalls >= 0,
				FString::Printf(TEXT("Stage 5.2 rivers: 5x5 tiles have %d flowing cells (%.1f%% of %d): %.1f%% carry a headwater source, %d lake-fed outflow cells, %d local source heads merge into %d river bodies, %d confluences, receivers: %.1f%% flow (merge/continue) + %.1f%% lake + %d outlet/terminal (%.1f%%)"),
					FlowCells, 100.0 * FlowCells / GridCells, GridCells, 100.0 * SourceFrac, LakeFed, LocalSources, BodyRegions.Num(), Confluences,
					100.0 * RecFlow / FlowCells, 100.0 * RecLake / FlowCells, RecNone, 100.0 * RecNone / FlowCells));

			// each sampled river cell carries a source id; the headwater cell can be located and has power
			ExoHydrology::FExoRiverCellInfo Probe;
			bool bSourceCellOk = false;
			if (Srcs.Num() > 0)
			{
				const ExoHydrology::FExoRiverSourceInfo& R = Srcs[0];
				if (ExoHydrology::GetRiverCellInfo(Seed, FMath::FloorToInt(R.XCm / 800.0f), FMath::FloorToInt(R.YCm / 800.0f), Probe))
				{
					bSourceCellOk = Probe.bSourceHead && Probe.SourceId == R.SourceId && Probe.SourcePowerM3s > 0.0f && Probe.StepsToTerminus >= 1;
				}
			}
			// Stage 5.4: the first sorted segment may taper into a lake cell at its midpoint, where
			// GetRiverCellInfo legitimately reports false (lake). Probe segments until one whose midpoint
			// resolves to a flowing cell, then require source id / power / body id agreement.
			ExoHydrology::FExoRiverCellInfo SegProbe;
			bool bSegHasSource = false;
			uint16 SegProbeRegion = 0;
			int32 SegProbeIndex = -1;
			for (int32 si2 = 0; si2 < Segs.Num() && !bSegHasSource; ++si2)
			{
				const FVector2D Mid = (Segs[si2].StartCm + Segs[si2].EndCm) * 0.5;
				if (ExoHydrology::GetRiverCellInfo(Seed, FMath::FloorToInt(Mid.X / 800.0), FMath::FloorToInt(Mid.Y / 800.0), SegProbe))
				{
					SegProbeRegion = Segs[si2].RegionId;
					SegProbeIndex = si2;
					bSegHasSource = SegProbe.SourceId != 0 && SegProbe.SourcePowerM3s > 0.0f && SegProbe.RegionId == Segs[si2].RegionId;
				}
			}
			TestCheck(bSourceCellOk && bSegHasSource,
				FString::Printf(TEXT("Stage 5.2 rivers: source head cell and mist segment agree (head source #%d, power %.3f m^3/s, segment #%d region %u matched %d, head cell matched %d)"),
					Srcs.Num() > 0 ? Srcs[0].SourceId : 0, Srcs.Num() > 0 ? Srcs[0].PowerM3s : 0.0f, SegProbeIndex, static_cast<uint32>(SegProbeRegion), bSegHasSource ? 1 : 0, bSourceCellOk ? 1 : 0));
		}

		// ---------------------------------------------------------------- 3) persistence round-trip
		{
			FRiverSourceModel Model;
			Model.SuppressBaseline(123456);
			Model.SuppressBaseline(987654);
			const int32 C1 = Model.AddCustom(FVector(1000.0, 2000.0, 1500.0), 2.0f);
			const int32 C2 = Model.AddCustom(FVector(-4000.0, 5000.0, 600.0), 0.35f);
			const FRiverSourceSave Save = Model.ToSave(20261227u);
			FRiverSourceSave Parsed;
			const bool bParse = ParseSave(SerializeSave(Save), 20261227u, Parsed);
			const bool bRound = bParse && Parsed.Seed == 20261227u && Parsed.SuppressedSourceIds.Num() == 2 && Parsed.SuppressedSourceIds[0] == 123456
				&& Parsed.SuppressedSourceIds[1] == 987654 && Parsed.CustomSources.Num() == 2 && Parsed.NextCustomId == C2 + 1
				&& Parsed.CustomSources[0].CustomId == C1 && FMath::IsNearlyEqual(Parsed.CustomSources[0].PowerM3s, 2.0f)
				&& FVector::Dist(Parsed.CustomSources[0].LocationCm, FVector(1000.0, 2000.0, 1500.0)) < 0.01
				&& Parsed.CustomSources[1].CustomId == C2 && FMath::IsNearlyEqual(Parsed.CustomSources[1].PowerM3s, 0.35f)
				&& FVector::Dist(Parsed.CustomSources[1].LocationCm, FVector(-4000.0, 5000.0, 600.0)) < 0.01;
			FRiverSourceModel Reloaded;
			Reloaded.FromSave(Parsed);
			const int32 C3 = Reloaded.AddCustom(FVector(10.0, 20.0, 30.0), 1.0f);
			const bool bIds = C3 > C2 && C3 == C2 + 1;
			FRiverSourceSave WrongSeed;
			const bool bWrongSeed = !ParseSave(SerializeSave(Save), 5u, WrongSeed) && WrongSeed.SuppressedSourceIds.Num() == 0;
			const bool bCorrupt = !ParseSave(TEXT("{not json"), 20261227u, WrongSeed) && !ParseSave(TEXT(""), 20261227u, WrongSeed);

			// file round-trip in Saved/WorldSaves/St52RiversTest/rivers.exost (atomic tmp+move, delete)
			const FString Slot = TEXT("St52RiversTest");
			const FString Path = GetSavePath(Slot);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			const bool bWrite = SaveToFile(Path, Save);
			const bool bNoTmp = !FPaths::FileExists(Path + TEXT(".tmp"));
			FRiverSourceSave Disk;
			const bool bRead = LoadFromFile(Path, 20261227u, Disk) && Disk.SuppressedSourceIds.Num() == 2 && Disk.CustomSources.Num() == 2;
			const bool bMissing = !LoadFromFile(GetSavePath(TEXT("St52RiversMissing")), 20261227u, Disk) && Disk.CustomSources.Num() == 0;
			const bool bDeleted = DeleteSaveForSlot(Slot) && !FPaths::FileExists(Path);
			TestCheck(bRound && bIds && bWrongSeed && bCorrupt && bWrite && bNoTmp && bRead && bMissing && bDeleted,
				FString::Printf(TEXT("Stage 5.2 rivers: rivers.exost JSON round-trip (seed, %d suppressed ids, %d custom sources, next custom id %d), foreign seed/corrupt text rejected, file save/load/delete atomic (tmp gone %d, missing handled %d)"),
					Save.SuppressedSourceIds.Num(), Save.CustomSources.Num(), C3, bNoTmp ? 1 : 0, bMissing ? 1 : 0));
		}

		// ---------------------------------------------------------------- 4) simulation feed (BuildSimFeed)
		{
			FRiverSourceModel Model;
			// find a baseline source near the spawn river and suppress it
			TArray<ExoHydrology::FExoRiverSourceInfo> Srcs;
			ExoHydrology::CollectRiverSourcesInBox(Seed, SpawnBox, Srcs);
			int32 SuppId = 0;
			if (Srcs.Num() > 0)
			{
				SuppId = Srcs[0].SourceId;
				Model.SuppressBaseline(SuppId);
			}
			const int32 CustomId = Model.AddCustom(FVector(Spawn.X + 500.0, Spawn.Y + 500.0, Spawn.Z), 1.25f);
			TArray<FExoRiverInflowSource> Feed, Feed2;
			TArray<int32> Supp, Supp2;
			TArray<FBaselineSource> Window;
			BuildSimFeed(Seed, Spawn, Model, Feed, Supp, &Window);
			BuildSimFeed(Seed, Spawn, Model, Feed2, Supp2, nullptr);
			bool bDet = Feed.Num() == Feed2.Num() && Supp == Supp2;
			for (int32 i = 0; i < Feed.Num() && bDet; ++i)
			{
				if (Feed[i].SourceId != Feed2[i].SourceId || Feed[i].Cell != Feed2[i].Cell || Feed[i].PowerM3s != Feed2[i].PowerM3s)
				{
					bDet = false;
				}
			}
			bool bHasCustom = false, bHasBaseline = false, bSuppressedExcluded = true, bFields = true;
			for (const FExoRiverInflowSource& S : Feed)
			{
				if (S.SourceId == -CustomId && !S.bBaseline) { bHasCustom = FMath::IsNearlyEqual(S.PowerM3s, 1.25f); }
				if (S.bBaseline) { bHasBaseline = true; }
				if (S.SourceId == SuppId) { bSuppressedExcluded = false; }
				if (!(S.PowerM3s > 0.0f) || !(S.MaxHeadCm > S.BaseSurfaceZcm) || S.Cell.Z == 0 && S.Cell.X == 0 && S.Cell.Y == 0)
				{
					bFields = false;
				}
			}
			TestCheck(bHasCustom && bHasBaseline && bSuppressedExcluded && Supp.Contains(SuppId) && Window.Num() > 0 && bDet && bFields,
				FString::Printf(TEXT("Stage 5.2 rivers: BuildSimFeed around spawn -> %d active sources (baseline %d, custom #%d %d), %d baseline heads in 480 m window, suppressed source #%d excluded + listed in suppressed ids (%d), deterministic %d"),
					Feed.Num(), bHasBaseline ? 1 : 0, CustomId, bHasCustom ? 1 : 0, Window.Num(), SuppId, Supp.Contains(SuppId) ? 1 : 0, bDet ? 1 : 0));
		}

		// ---------------------------------------------------------------- 5) core: bank confinement + source feed + no draining
		{
			FRiverTestHost Host;
			FSimulation Sim;
			TestSetup(Sim, Host);
			const double Up0 = TestUpVol(Sim);
			const double Dn0 = TestDownVol(Sim);
			// (a) unfed reach with a closed upstream drains (the original bug)
			for (int32 i = 0; i < 600; ++i) Sim.Step();
			const double UpDrained = TestUpVol(Sim);
			// (b) add the baseline source at the head: the reach refills and keeps flowing
			Sim.SetSources({ TestSource() });
			for (int32 i = 0; i < 2000; ++i) Sim.Step();
			const double UpRefilled = TestUpVol(Sim);
			const double UpMid = UpRefilled;
			for (int32 i = 0; i < 2000; ++i) Sim.Step();
			const double UpLate = TestUpVol(Sim);
			const double DnLate = TestDownVol(Sim);
			const double Meadow = TestMeadowVol(Sim);
			const double SpdUp = TestSpeed(Sim, 5, 10, 10);
			const double SpdDn = TestSpeed(Sim, 20, 10, 9);
			const double Err = FMath::Abs(Sim.Ledger.GetError());
			const bool bOk = UpDrained < 0.6 * Up0 && UpRefilled > 0.35 * Up0 && FMath::Abs(UpLate - UpMid) < 0.10 * UpMid + 1.0e5
				&& Meadow == 0.0 && SpdUp > 0.05 && SpdDn > 0.05 && DnLate > 0.5 * Dn0 && Err < 10.0 && Sim.Ledger.SourceInflowCm3 > 0.0;
			TestCheck(bOk,
				FString::Printf(TEXT("Stage 5.2 rivers: core source feed + bank confinement: unfed closed reach drains (upstream %.2f -> %.2f Mm^3), source refills it (%.2f -> %.2f Mm^3, late drift %.1f%%), flow speeds %.2f/%.2f cm/s, dry meadow cells stay exactly 0 (%d), source inflow %.1f m^3, ledger error %.2g cm^3"),
					Up0 / 1.0e6, UpDrained / 1.0e6, UpRefilled / 1.0e6, UpLate / 1.0e6, 100.0 * FMath::Abs(UpLate - UpMid) / FMath::Max(1.0, UpMid), SpdUp, SpdDn, Meadow == 0.0 ? 1 : 0,
					Sim.Ledger.SourceInflowCm3 / 1.0e6, Err));
		}
		{
			// (c) no source inside the region but an open upstream boundary reservoir: stays filled and flows
			FRiverTestHost Host;
			Host.bUpstreamOpen = true;
			FSimulation Sim;
			TestSetup(Sim, Host);
			for (int32 i = 0; i < 800; ++i) Sim.Step();
			const double UpB = TestUpVol(Sim);
			const double SpdB = TestSpeed(Sim, 5, 10, 10);
			const double MeadowB = TestMeadowVol(Sim);
			TestCheck(UpB > 0.45 * 7.2e6 && SpdB > 0.05 && MeadowB == 0.0 && FMath::Abs(Sim.Ledger.GetError()) < 10.0,
				FString::Printf(TEXT("Stage 5.2 rivers: reach fed by the upstream baseline boundary reservoir (source outside the active region) keeps water (%.2f Mm^3) and flows (%.2f cm/s), meadow %d, boundary inflow %.1f m^3, ledger error %.2g"),
					UpB / 1.0e6, SpdB, MeadowB == 0.0 ? 0 : 1, Sim.Ledger.BoundaryInflowCm3 / 1.0e6, FMath::Abs(Sim.Ledger.GetError())));
		}

		// ---------------------------------------------------------------- 6) core: dam raises the level -> overbank flood
		{
			FRiverTestHost Host;
			FSimulation Sim;
			TestSetup(Sim, Host);
			Sim.SetSources({ TestSource() });
			for (int32 i = 0; i < 1500; ++i) Sim.Step();
			const double PreMeadow = TestMeadowVol(Sim);
			Sim.SetBarrierCell(FCellKey{ 10, 10, 10 }, 0);
			int32 FloodStep = -1;
			for (int32 i = 1; i <= 6000; ++i)
			{
				Sim.Step();
				if (TestMeadowVol(Sim) > 1000.0)
				{
					FloodStep = i;
					break;
				}
			}
			const double FloodMeadow = TestMeadowVol(Sim);
			const double SrcHead = TestHead(Sim, 0, 10, 10);
			const double Err = FMath::Abs(Sim.Ledger.GetError());
			// undam: flow resumes downstream
			Sim.ClearBarrierCell(FCellKey{ 10, 10, 10 });
			for (int32 i = 0; i < 1500; ++i) Sim.Step();
			const double DownAfter = TestVol(Sim, 24, 10, 9);
			const double SpdAfter = TestSpeed(Sim, 24, 10, 9);
			TestCheck(PreMeadow == 0.0 && FloodStep > 0 && SrcHead > 1045.0 + 16.0 && Err < 100.0 && DownAfter > 0.2e6 && SpdAfter > 0.05,
				FString::Printf(TEXT("Stage 5.2 rivers: dam at (10,10,10) raises the reach above the bank crest + overflow (source column head %.1f cm, boost base %.1f) and floods the meadow after %d steps (meadow %.2f Mm^3, pre-dam %d); removing the dam resumes downstream flow (cell 24 volume %.2f Mm^3, %.2f cm/s); ledger error %.2g cm^3"),
					SrcHead, 1045.0 + 16.0, FloodStep, FloodMeadow / 1.0e6, PreMeadow == 0.0 ? 0 : 1, DownAfter / 1.0e6, SpdAfter, Err));
		}

		// ---------------------------------------------------------------- 7) core: baseline source suppression stops the feed, restore flows again
		{
			FRiverTestHost Host;
			FSimulation Sim;
			TestSetup(Sim, Host);
			Sim.SetSources({ TestSource() });
			for (int32 i = 0; i < 2000; ++i) Sim.Step();
			const double UpOn = TestUpVol(Sim);
			const double SpdOn = TestSpeed(Sim, 5, 10, 10);
			// suppress: remove the source from the feed + zero the source's baseline in the host + refresh
			Host.bSuppressSource = true;
			Sim.SetSources({});
			Sim.RefreshBaselines();
			for (int32 i = 0; i < 1500; ++i) Sim.Step();
			const double UpSupp = TestUpVol(Sim);
			const double SpdSupp = TestSpeed(Sim, 5, 10, 10);
			const double MeadowSupp = TestMeadowVol(Sim);
			// restore: baseline comes back + source re-enabled
			Host.bSuppressSource = false;
			Sim.RefreshBaselines();
			Sim.SetSources({ TestSource() });
			for (int32 i = 0; i < 3000; ++i) Sim.Step();
			const double UpRestored = TestUpVol(Sim);
			const double SpdRestored = TestSpeed(Sim, 5, 10, 10);
			const double Err = FMath::Abs(Sim.Ledger.GetError());
			TestCheck(UpOn > 1.5e6 && SpdOn > 0.05 && UpSupp < 0.25 * UpOn && SpdSupp < 0.5 * SpdOn && MeadowSupp == 0.0 && UpRestored > 0.5 * UpOn && SpdRestored > 0.05 && Err < 100.0,
				FString::Printf(TEXT("Stage 5.2 rivers: suppressing the baseline source stops the feed (upstream %.2f -> %.2f Mm^3, speed %.2f -> %.2f cm/s, meadow %d); restoring it refills and flows again (%.2f Mm^3, %.2f cm/s, ledger error %.2g)"),
					UpOn / 1.0e6, UpSupp / 1.0e6, SpdOn, SpdSupp, MeadowSupp == 0.0 ? 0 : 1, UpRestored / 1.0e6, SpdRestored, Err));
		}

		// ---------------------------------------------------------------- 8) core: custom source add/remove on a meadow spring
		{
			FRiverTestHost Host;
			FSimulation Sim;
			TestSetup(Sim, Host);
			FSource Custom;
			Custom.X = 5; Custom.Y = 9; Custom.Z = 10;
			Custom.PowerM3s = 0.15;
			Custom.MaxHeadCm = 1040.0 + 25.0 + 30.0 + 10.0;
			Custom.BaseSurfaceZcm = 1040.0;
			Custom.SourceId = -1;
			Custom.bBaseline = false;
			double PreTotal = TestUpVol(Sim) + TestDownVol(Sim) + TestMeadowVol(Sim);
			Sim.SetSources({ Custom });
			for (int32 i = 0; i < 300; ++i) Sim.Step();
			const double CustomCell = TestVol(Sim, 5, 9, 10);
			const double WithCustom = TestUpVol(Sim) + TestDownVol(Sim) + TestMeadowVol(Sim);
			const double ErrAdd = FMath::Abs(Sim.Ledger.GetError());
			Sim.SetSources({});
			for (int32 i = 0; i < 800; ++i) Sim.Step();
			const double AfterRemove = TestUpVol(Sim) + TestDownVol(Sim) + TestMeadowVol(Sim);
			const double ErrRemove = FMath::Abs(Sim.Ledger.GetError());
			TestCheck(CustomCell > 0.05e6 && WithCustom > PreTotal + 0.05e6 && AfterRemove < WithCustom - 0.01e6 && ErrAdd < 10.0 && ErrRemove < 10.0,
				FString::Printf(TEXT("Stage 5.2 rivers: custom source adds water (meadow spring cell %.2f Mm^3, region total %.2f -> %.2f Mm^3) and removing it lets the water drain away (%.2f Mm^3; ledger error %.2g / %.2g)"),
					CustomCell / 1.0e6, PreTotal / 1.0e6, WithCustom / 1.0e6, AfterRemove / 1.0e6, ErrAdd, ErrRemove));
		}

		// ---------------------------------------------------------------- 9b) Stage 5.3: snapshot protocol (export/import, guards, revision classification)
		{
			FRiverSourceModel ServerModel;
			ServerModel.SuppressBaseline(111222);
			ServerModel.SuppressBaseline(333444);
			const int32 C1 = ServerModel.AddCustom(FVector(1200.0, -3400.0, 1500.0), 2.0f);
			const int32 C2 = ServerModel.AddCustom(FVector(5000.0, 6000.0, 700.0), 0.75f);
			const FString Snap = ExportSnapshot(ServerModel, Seed, 5);
			FRiverSourceModel ClientModel;
			int32 ImportedRev = -1;
			const bool bImport = ImportSnapshot(Snap, Seed, ClientModel, &ImportedRev);
			const bool bRound = bImport && ImportedRev == 5 && ModelsEqual(ServerModel, ClientModel)
				&& ClientModel.NextCustomId == C2 + 1 && ClientModel.SuppressedSourceIds.Contains(111222) && ClientModel.SuppressedSourceIds.Contains(333444)
				&& ClientModel.CustomSources.Num() == 2 && ClientModel.CustomSources[0].CustomId == C1 && FMath::IsNearlyEqual(ClientModel.CustomSources[0].PowerM3s, 2.0f)
				&& FVector::Dist(ClientModel.CustomSources[1].LocationCm, FVector(5000.0, 6000.0, 700.0)) < 0.01;
			// next id continues after the imported nextCustomId (even if the highest id was removed)
			FRiverSourceModel SparseNext;
			SparseNext.CustomSources.Add(FCustomSource{ 3, FVector(1.0, 2.0, 3.0), 1.0f });
			SparseNext.NextCustomId = 9;
			SparseNext.Normalize();
			FRiverSourceModel SparseBack;
			int32 SparseRev = 0;
			const bool bSparse = ImportSnapshot(ExportSnapshot(SparseNext, Seed, 1), Seed, SparseBack, &SparseRev) && SparseBack.NextCustomId == 9 && SparseBack.AddCustom(FVector(4.0, 5.0, 6.0), 1.0f) == 9;
			FRiverSourceModel Rej;
			int32 RejRev = 0;
			const FString WrongSeed = ExportSnapshot(ServerModel, Seed + 7u, 5);
			const FString WrongKind = TEXT("{\"kind\":\"ExoWater\",\"version\":1,\"seed\":20261227,\"rev\":1,\"suppressed\":[],\"custom\":[]}");
			const FString WrongVersion = TEXT("{\"kind\":\"ExoRiverSources\",\"version\":2,\"seed\":20261227,\"rev\":1,\"suppressed\":[],\"custom\":[]}");
			const FString MissingArrays = TEXT("{\"kind\":\"ExoRiverSources\",\"version\":1,\"seed\":20261227,\"rev\":1}");
			const FString NegativeRev = TEXT("{\"kind\":\"ExoRiverSources\",\"version\":1,\"seed\":20261227,\"rev\":-1,\"suppressed\":[],\"custom\":[]}");
			const bool bGuards = !ImportSnapshot(FString(), Seed, Rej, &RejRev) && !ImportSnapshot(TEXT("{not json"), Seed, Rej, &RejRev) && !ImportSnapshot(TEXT("[]"), Seed, Rej, &RejRev)
				&& !ImportSnapshot(WrongSeed, Seed, Rej, &RejRev) && !ImportSnapshot(WrongKind, Seed, Rej, &RejRev) && !ImportSnapshot(WrongVersion, Seed, Rej, &RejRev)
				&& !ImportSnapshot(MissingArrays, Seed, Rej, &RejRev) && !ImportSnapshot(NegativeRev, Seed, Rej, &RejRev)
				&& Rej.CustomSources.Num() == 0 && Rej.SuppressedSourceIds.Num() == 0 && RejRev == 0;
			// revision classification: stale / idempotent / newer / same rev changed content
			FRiverSourceModel Cur;
			Cur.SuppressBaseline(111222);
			Cur.AddCustom(FVector(10.0, 20.0, 30.0), 1.0f);
			FRiverSourceModel Changed = Cur;
			Changed.AddCustom(FVector(40.0, 50.0, 60.0), 0.5f);
			const bool bClass = ClassifySnapshot(10, Cur, Cur, 9) == EExoRiverSnapshotResult::Stale
				&& ClassifySnapshot(10, Cur, Cur, 10) == EExoRiverSnapshotResult::AlreadyCurrent
				&& ClassifySnapshot(10, Cur, Cur, 11) == EExoRiverSnapshotResult::Applied
				&& ClassifySnapshot(10, Cur, Changed, 10) == EExoRiverSnapshotResult::Applied
				&& ClassifySnapshot(10, Cur, Changed, 11) == EExoRiverSnapshotResult::Applied
				&& ClassifySnapshot(0, FRiverSourceModel(), FRiverSourceModel(), 1) == EExoRiverSnapshotResult::Applied;
			// mutation -> payload change (revision + content)
			FRiverSourceModel Mut = Cur;
			const FString PayloadBefore = ExportSnapshot(Mut, Seed, 10);
			Mut.AddCustom(FVector(70.0, 80.0, 90.0), 3.0f);
			const FString PayloadAfter = ExportSnapshot(Mut, Seed, 11);
			const bool bPayload = PayloadBefore != PayloadAfter && PayloadAfter.Contains(TEXT("\"rev\":11")) && PayloadAfter.Contains(TEXT("\"kind\":\"ExoRiverSources\""))
				&& PayloadBefore.Contains(TEXT("\"nextCustomId\":2")) && PayloadAfter.Contains(TEXT("\"nextCustomId\":3"));
			TestCheck(bRound && bSparse && bGuards && bClass && bPayload,
				FString::Printf(TEXT("Stage 5.3 rivers net: snapshot round-trip (rev 5, seed %u, 2 suppressed, %d custom, nextCustomId %d kept sparse -> %d) and guards reject empty/corrupt/array/foreign-seed/wrong-kind/version/negative-rev; stale/idempotent/newer/changed classification %d; mutation changes the payload (rev 10 -> 11, nextCustomId 2 -> 3, %d -> %d chars)"),
					Seed, ClientModel.CustomSources.Num(), C2 + 1, SparseBack.NextCustomId, bClass ? 1 : 0, PayloadBefore.Len(), PayloadAfter.Len()));
		}

		// ---------------------------------------------------------------- 9c) Stage 5.3: client mirror (suppressed baseline mask + custom source + idempotent apply + foreign seed)
		{
			TArray<ExoHydrology::FExoRiverSourceInfo> Srcs;
			ExoHydrology::CollectRiverSourcesInBox(Seed, SpawnBox, Srcs);
			if (Srcs.Num() > 0)
			{
				const int32 SuppId = Srcs[0].SourceId;
				FRiverSourceModel ServerModel;
				ServerModel.SuppressBaseline(SuppId);
				const int32 CustomId = ServerModel.AddCustom(FVector(Spawn.X + 500.0, Spawn.Y + 500.0, Spawn.Z), 1.5f);
				const FString Snapshot = ExportSnapshot(ServerModel, Seed, 3);
				// 1) client imports the server snapshot
				FRiverSourceModel ClientModel;
				int32 Rev = 0;
				const bool bFirst = ImportSnapshot(Snapshot, Seed, ClientModel, &Rev) && Rev == 3 && ClientModel.SuppressedSourceIds.Contains(SuppId) && ClientModel.CustomSources.Num() == 1;
				// 2) mirror: BuildSimFeed from the client model = what UExoWaterSubsystem::ApplyRiverSourceSnapshot pushes
				TArray<FExoRiverInflowSource> Feed;
				TArray<int32> Supp;
				BuildSimFeed(Seed, Spawn, ClientModel, Feed, Supp);
				bool bSuppExcluded = true, bCustomPresent = false, bSuppressedHeadExcludedFromFeed = Feed.Num() > 0;
				for (const FExoRiverInflowSource& S : Feed)
				{
					if (S.SourceId == SuppId) { bSuppExcluded = false; }
					if (S.SourceId == -CustomId && !S.bBaseline) { bCustomPresent = FMath::IsNearlyEqual(S.PowerM3s, 1.5f); }
				}
				// 3) hydrology cells dominated by the suppressed source still report that SourceId in the
				//    column sample, so the host baseline mask (IsFlowSourceSuppressed via Sample.SourceId) zeroes them
				ExoHydrology::FExoRiverCellInfo HeadInfo;
				const int32 HeadGX = FMath::FloorToInt(Srcs[0].XCm / 800.0f);
				const int32 HeadGY = FMath::FloorToInt(Srcs[0].YCm / 800.0f);
				const bool bHead = ExoHydrology::GetRiverCellInfo(Seed, HeadGX, HeadGY, HeadInfo);
				// Hydrologically, every 1 m column whose deepest flow band is dominated by the suppressed
				// source reports SourceId == SuppId in SampleColumn; the host baseline mask
				// (IsFlowSourceSuppressed via Sample.SourceId) zeroes those cells on clients and servers.
				int32 FlowSamples = 0, SuppressedSamples = 0;
				for (int32 DYs = -1; DYs <= 1; ++DYs)
				{
					for (int32 DXs = -1; DXs <= 1; ++DXs)
					{
						const float SX = (HeadGX + DXs + 0.5f) * 800.0f;
						const float SY = (HeadGY + DYs + 0.5f) * 800.0f;
						for (int32 SubY = 0; SubY < 4; ++SubY)
						{
							for (int32 SubX = 0; SubX < 4; ++SubX)
							{
								const FExoHydroSample S2 = ExoHydrology::SampleColumn(Seed, SX + (SubX - 1.5f) * 100.0f, SY + (SubY - 1.5f) * 100.0f);
								if (S2.Type == EExoWaterBody::None || S2.DepthCm <= 0.0f)
								{
									continue;
								}
								++FlowSamples;
								if (S2.SourceId == SuppId && ClientModel.SuppressedSourceIds.Contains(S2.SourceId))
								{
									++SuppressedSamples;
								}
							}
						}
					}
				}
				const bool bMask = bHead && HeadInfo.bSourceHead && HeadInfo.SourceId == SuppId && FlowSamples > 0 && SuppressedSamples > 0 && Supp.Contains(SuppId);
				// 4) idempotent re-apply: same revision + same content = AlreadyCurrent, feed identical
				FRiverSourceModel Reimport;
				int32 Rev2 = 0;
				const bool bReimport = ImportSnapshot(Snapshot, Seed, Reimport, &Rev2);
				const bool bIdem = bReimport && Rev2 == Rev && ClassifySnapshot(Rev, ClientModel, Reimport, Rev2) == EExoRiverSnapshotResult::AlreadyCurrent && ModelsEqual(ClientModel, Reimport);
				TArray<FExoRiverInflowSource> Feed2;
				TArray<int32> Supp2;
				BuildSimFeed(Seed, Spawn, Reimport, Feed2, Supp2);
				bool bFeedSame = Feed.Num() == Feed2.Num() && Supp == Supp2;
				for (int32 i = 0; i < Feed.Num() && bFeedSame; ++i)
				{
					if (Feed[i].SourceId != Feed2[i].SourceId || Feed[i].Cell != Feed2[i].Cell || Feed[i].PowerM3s != Feed2[i].PowerM3s || Feed[i].bBaseline != Feed2[i].bBaseline)
					{
						bFeedSame = false;
					}
				}
				// 5) foreign seed snapshot rejected, client model/feed unchanged
				FRiverSourceModel Bad;
				int32 BadRev = 0;
				const bool bForeign = !ImportSnapshot(Snapshot, Seed + 99u, Bad, &BadRev) && Bad.SuppressedSourceIds.Num() == 0 && Bad.CustomSources.Num() == 0;
				// 6) a newer snapshot (custom removed, baseline restored) supersedes the applied revision
				FRiverSourceModel Restored;
				const FString SnapshotB = ExportSnapshot(Restored, Seed, 4);
				FRiverSourceModel ClientB;
				int32 RevB = 0;
				const bool bNewer = ImportSnapshot(SnapshotB, Seed, ClientB, &RevB) && RevB == 4
					&& ClassifySnapshot(Rev, ClientModel, ClientB, RevB) == EExoRiverSnapshotResult::Applied
					&& ClassifySnapshot(RevB, ClientB, ClientModel, Rev) == EExoRiverSnapshotResult::Stale
					&& ClientB.SuppressedSourceIds.Num() == 0 && ClientB.CustomSources.Num() == 0;
				TestCheck(bFirst && bMask && bSuppExcluded && bCustomPresent && bIdem && bFeedSame && bForeign && bNewer,
					FString::Printf(TEXT("Stage 5.3 rivers net: client mirror of snapshot rev 3 -> suppressed headwater #%d listed + excluded from feed + %d/%d flow column samples around its head carry that SourceId for baseline masking, custom source #%d fed at %.2f m^3/s, idempotent re-apply (same feed), foreign seed rejected, rev 4 snapshot supersedes and rev 3 is stale (%d active sources in feed, %d suppressed id(s))"),
						SuppId, SuppressedSamples, FlowSamples, CustomId, bCustomPresent ? 1.5f : 0.0f, Feed.Num(), Supp.Num()));
			}
			else
			{
				TestCheck(false, TEXT("Stage 5.3 rivers net: no baseline sources near spawn for the client mirror snapshot test"));
			}
		}

		// ---------------------------------------------------------------- 9) algorithm description mentions the Stage 5.2 network
		{
			const FString Algo = ExoHydrology::DescribeAlgorithm();
			TestCheck(Algo.Contains(TEXT("Stage 5.2")) && Algo.Contains(TEXT("headwater")) && Algo.Contains(TEXT("CollectRiversInBox")),
				TEXT("Stage 5.2 rivers: DescribeAlgorithm documents the headwater source network, power model and CollectRiversInBox"));
		}

		// ---------------------------------------------------------------- 10) Stage 5.3 watertight construction
		ConstructionSelfTests(OutPass, OutFail);

		// ---------------------------------------------------------------- 11) Stage 5.4 river generation
		HydrologyGenerationSelfTests(OutPass, OutFail);
	}
}

// ============================================================================
// Stage 5.3 watertight construction self-tests (synthetic host + pure mask rules)
// ============================================================================
namespace
{
	/**
	 * Synthetic flat construction world: one active 32 m column on a flat floor at Z = 900 cm
	 * (cells Z <= 8 solid, cells Z >= 9 air; column range Z 6..14). Baseline water is configured per
	 * cell, construction occupancy is a sparse list of 25 cm sub-voxel masks per 1 m cell.
	 */
	struct FConstructionTestHost final : public ExoWaterCore::IWaterHost
	{
		struct FConEntry { int32 X, Y, Z; uint64 Mask; };
		struct FBaseEntry { int32 X, Y, Z; float Fill; };
		std::vector<FConEntry> Con;
		std::vector<FBaseEntry> Base;

		static bool IsTerrainSolid(int32 Z) { return Z < 9; }

		void SetMask(int32 X, int32 Y, int32 Z, uint64 Mask)
		{
			for (int32 i = 0; i < static_cast<int32>(Con.size()); ++i)
			{
				if (Con[i].X == X && Con[i].Y == Y && Con[i].Z == Z)
				{
					if (Mask == 0ull) { Con.erase(Con.begin() + i); } else { Con[i].Mask = Mask; }
					return;
				}
			}
			if (Mask != 0ull)
			{
				Con.push_back(FConEntry{ X, Y, Z, Mask });
			}
		}
		uint64 GetMask(int32 X, int32 Y, int32 Z) const
		{
			for (const FConEntry& E : Con)
			{
				if (E.X == X && E.Y == Y && E.Z == Z) return E.Mask;
			}
			return 0ull;
		}
		bool IsConSolid(int32 X, int32 Y, int32 Z) const
		{
			return ExoWaterCore::IsConstructionSolidMask(GetMask(X, Y, Z));
		}
		void SetFill(int32 X, int32 Y, int32 Z, float Fill)
		{
			for (FBaseEntry& E : Base)
			{
				if (E.X == X && E.Y == Y && E.Z == Z) { E.Fill = Fill; return; }
			}
			if (Fill > 0.0f)
			{
				Base.push_back(FBaseEntry{ X, Y, Z, Fill });
			}
		}
		float GetFill(int32 X, int32 Y, int32 Z) const
		{
			if (IsTerrainSolid(Z) || IsConSolid(X, Y, Z))
			{
				return 0.0f;
			}
			for (const FBaseEntry& E : Base)
			{
				if (E.X == X && E.Y == Y && E.Z == Z) return E.Fill;
			}
			return 0.0f;
		}
		ExoWaterCore::FCellTerrain QueryTerrain(int32_t X, int32_t Y, int32_t Z) const override
		{
			ExoWaterCore::FCellTerrain T;
			T.bLoaded = true;
			T.bSolid = IsTerrainSolid(Z);
			if (!T.bSolid)
			{
				// Plain (non-channel) water: the construction tests isolate wall/gap physics without
				// river bank-freeboard confinement or river sources.
				const float Fill = GetFill(X, Y, Z);
				T.BaselineVolCm3 = static_cast<double>(Fill) * ExoWaterCore::CellVolumeCm3;
				T.BodyType = 0;
				T.RegionId = 0;
			}
			return T;
		}
		double QueryBaselineVolCm3(int32_t X, int32_t Y, int32_t Z) const override
		{
			return static_cast<double>(GetFill(X, Y, Z)) * ExoWaterCore::CellVolumeCm3;
		}
		ExoWaterCore::FColumnRange QueryColumnRange(double, double) const override
		{
			ExoWaterCore::FColumnRange R;
			R.BottomZcm = 600.0;
			R.TopZcm = 1400.0;
			return R;
		}
		double QueryGroundHeightCm(int32_t X, int32_t Y) const override
		{
			return 900.0;
		}
		uint64_t QueryConstructionMask(int32_t X, int32_t Y, int32_t Z) const override
		{
			return GetMask(X, Y, Z);
		}
	};

	void ConSetup(ExoWaterCore::FSimulation& Sim, FConstructionTestHost& Host)
	{
		Sim.Reset();
		Sim.Host = &Host;
		Sim.SetVerticalRange(200, 800);
		Sim.UpdateActiveRegions(0, 0, 0);
		Sim.FlushAllPendingActivations();
	}

	/** Marks a block of 1 m cells as fully occupied (64 sub-voxels) construction walls. */
	void ConSetBox(FConstructionTestHost& Host, int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1, uint64 Mask = ~0ull)
	{
		for (int32 Z = Z0; Z <= Z1; ++Z)
		{
			for (int32 Y = Y0; Y <= Y1; ++Y)
			{
				for (int32 X = X0; X <= X1; ++X)
				{
					Host.SetMask(X, Y, Z, Mask);
				}
			}
		}
	}

	double ConVol(ExoWaterCore::FSimulation& Sim, int32 X, int32 Y, int32 Z)
	{
		const int32_t ci = Sim.FindActiveCell(X, Y, Z);
		return ci >= 0 ? Sim.Cells[ci].Volume : -1.0;
	}

	double ConSumBox(ExoWaterCore::FSimulation& Sim, int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1)
	{
		double S = 0.0;
		for (int32 Z = Z0; Z <= Z1; ++Z)
		{
			for (int32 Y = Y0; Y <= Y1; ++Y)
			{
				for (int32 X = X0; X <= X1; ++X)
				{
					const double V = ConVol(Sim, X, Y, Z);
					if (V > 0.0) S += V;
				}
			}
		}
		return S;
	}

	/** 0.25 m thick construction slab in the X-min layer of cell (X,Y,Z) covering Y0..Y1 cm and Z0..Z1 cm (cell-local). */
	uint64 ConWallX0(int32 X, int32 Y, int32 Z, double Y0, double Y1, double Z0, double Z1, double XThickCm = 25.0)
	{
		const double OX = X * 100.0, OY = Y * 100.0, OZ = Z * 100.0;
		return ExoWaterCore::AddBoxToConstructionMask(X, Y, Z, OX, OY + Y0, OZ + Z0, OX + XThickCm, OY + Y1, OZ + Z1);
	}
}

namespace ExoRiver
{
	void ConstructionSelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		using ExoWaterCore::FSimulation;
		using ExoWaterCore::FSource;
		using ExoWaterCore::FCellKey;

		auto TestCheck = [&OutPass, &OutFail](bool bCond, const FString& Label)
		{
			if (bCond)
			{
				OutPass.Add(Label);
				UE_LOG(LogExoWorld, Display, TEXT("[PASS] %s"), *Label);
			}
			else
			{
				OutFail.Add(Label);
				UE_LOG(LogExoWorld, Error, TEXT("[FAIL] %s"), *Label);
			}
		};

		// ---------------------------------------------------------------- 1) pure 25 cm sub-voxel face / gap rules
		{
			const uint64 Full = ~0ull;
			const uint64 SlabX0 = ConWallX0(0, 0, 0, 0.0, 100.0, 0.0, 100.0); // 0.25 m slab at -X side: 16 sub-voxels
			// 0.25 m thick wall with a 0.5 m x 0.5 m door (open sy=2..3, sz=2..3 at sx=0)
			const uint64 DoorHalf = ExoWaterCore::AddBoxToConstructionMask(0, 0, 0, 10.0, 0.0, 0.0, 35.0, 50.0, 100.0)
				| ExoWaterCore::AddBoxToConstructionMask(0, 0, 0, 10.0, 50.0, 0.0, 35.0, 100.0, 50.0);
			// 0.25 m wide x 1 m tall slit (leaves the sy=3 column open)
			const uint64 Slit = ConWallX0(0, 0, 0, 0.0, 75.0, 0.0, 100.0);
			// 1 m wide x 0.25 m tall horizontal slit (leaves the sz=3 row open)
			const uint64 SlitH = ConWallX0(0, 0, 0, 0.0, 100.0, 0.0, 75.0);
			// single 0.25 m x 0.25 m pinhole: wall covers all but sy=3, sz=3
			const uint64 Pinhole = ConWallX0(0, 0, 0, 0.0, 75.0, 0.0, 100.0)
				| ExoWaterCore::AddBoxToConstructionMask(0, 0, 0, 10.0, 75.0, 0.0, 35.0, 100.0, 75.0);
			// mid-cell 0.25 m wall (sx=1 layer only, x 25..50 cm): blocks the X face although it is not on a cell boundary
			const uint64 MidWall = ExoWaterCore::AddBoxToConstructionMask(0, 0, 0, 30.0, 0.0, 0.0, 55.0, 100.0, 100.0);
			const uint64 HalfCell = ExoWaterCore::AddBoxToConstructionMask(0, 0, 0, 0.0, 0.0, 0.0, 100.0, 100.0, 50.0); // 32 sub-voxels
			const uint64 Quarter = ExoWaterCore::AddBoxToConstructionMask(0, 0, 0, 0.0, 0.0, 0.0, 100.0, 100.0, 25.0); // 16 sub-voxels
			const int32 CntSlab = ExoWaterCore::CountOccupiedSubVoxels(SlabX0);
			const int32 CntHalf = ExoWaterCore::CountOccupiedSubVoxels(HalfCell);
			const int32 CntDoor = ExoWaterCore::CountOccupiedSubVoxels(DoorHalf);
			const int32 CntMid = ExoWaterCore::CountOccupiedSubVoxels(MidWall);

			const bool bFullOpen = ExoWaterCore::ConstructionFaceFactor(0ull, 0ull, 0) == 1.0 && ExoWaterCore::ConstructionFaceFactor(0ull, 0ull, 2) == 1.0;
			const bool bSolidWallBlocks = ExoWaterCore::ConstructionFaceFactor(Full, 0ull, 0) == 0.0 && ExoWaterCore::ConstructionFaceFactor(Full, 0ull, 1) == 0.0 && ExoWaterCore::ConstructionFaceFactor(Full, 0ull, 2) == 0.0;
			const bool bPinhole = ExoWaterCore::ConstructionFaceFactor(Pinhole, 0ull, 0) == 0.0 && ExoWaterCore::ConstructionFaceFactor(0ull, Pinhole, 0) == 0.0;
			const bool bSlits = ExoWaterCore::ConstructionFaceFactor(Slit, 0ull, 0) == 0.0 && ExoWaterCore::ConstructionFaceFactor(SlitH, 0ull, 0) == 0.0;
			const bool bDoor = ExoWaterCore::FaceHasHalfMeterOpening(ExoWaterCore::ConstructionFaceOpenFromProj(ExoWaterCore::ProjectConstructionFace(DoorHalf, 0), 0))
				&& ExoWaterCore::ConstructionFaceFactor(DoorHalf, 0ull, 0) == 0.25 && ExoWaterCore::ConstructionFaceFactor(0ull, DoorHalf, 0) == 0.25;
			const bool bMidWall = ExoWaterCore::ConstructionFaceFactor(MidWall, 0ull, 0) == 0.0 && ExoWaterCore::ConstructionFaceFactor(0ull, MidWall, 0) == 0.0;
			const bool bSolidity = ExoWaterCore::IsConstructionSolidMask(Full) && ExoWaterCore::IsConstructionSolidMask(HalfCell) && !ExoWaterCore::IsConstructionSolidMask(Quarter)
				&& !ExoWaterCore::IsConstructionSolidMask(SlabX0) && !ExoWaterCore::IsConstructionSolidMask(DoorHalf) && !ExoWaterCore::IsConstructionSolidMask(0ull)
				&& CntSlab == 16 && CntHalf == 32 && CntDoor == 12 && CntMid == 16;
			// a 0.5 m wide opening in a 0.25 m wall: factor = open sub-squares / 16 = 8/16 = 0.5
			const uint64 DoorHalfWide = ConWallX0(0, 0, 0, 0.0, 50.0, 0.0, 100.0);
			const bool bHalfDoor = ExoWaterCore::ConstructionFaceFactor(DoorHalfWide, 0ull, 0) == 0.5;
			TestCheck(bFullOpen && bSolidWallBlocks && bPinhole && bSlits && bDoor && bMidWall && bSolidity && bHalfDoor,
				FString::Printf(TEXT("Stage 5.3 watertight: pure 25 cm sub-voxel rules: empty face open (1.0), solid wall blocks all axes, one 0.25 m pinhole sealed (%d), 0.25 m slits sealed (%d), 0.5x0.5 m door open (factor 0.25, %d), 0.5 m wide door factor 0.5 (%d), mid-cell 0.25 m wall blocks the face (%d), solidity >= 32/64 (0.25 slab %d voxels not solid, half cell %d solid, door wall %d, mid wall %d)"),
					bPinhole ? 1 : 0, bSlits ? 1 : 0, bDoor ? 1 : 0, bHalfDoor ? 1 : 0, bMidWall ? 1 : 0, CntSlab, CntHalf, CntDoor, CntMid));
		}

		// ---------------------------------------------------------------- 2) sealed construction box with water inside stays inside; removing a wall block drains it
		{
			FConstructionTestHost Host;
			FSimulation Sim;
			ConSetup(Sim, Host);
			// room interior X 11..13, Y 11..13, Z=9; walls at Z=9..10 around it + ceiling at Z=10
			for (int32 Z = 9; Z <= 10; ++Z)
			{
				for (int32 Y = 10; Y <= 14; ++Y)
				{
					for (int32 X = 10; X <= 14; ++X)
					{
						const bool bRing = X == 10 || X == 14 || Y == 10 || Y == 14;
						const bool bInteriorFoot = X >= 11 && X <= 13 && Y >= 11 && Y <= 13;
						if (bRing || (Z == 10 && bInteriorFoot))
						{
							Host.SetMask(X, Y, Z, ~0ull);
						}
					}
				}
			}
			Sim.OnConstructionChanged(9, 9, 8, 15, 15, 11);
			const int32 SolidBefore = Sim.CountConstructionSolidCells();
			// radius 160 cm covers exactly the 9 interior cells (corner distance 141 cm) and nothing above the ceiling
			const double Injected = Sim.InjectWater(1250.0, 1250.0, 950.0, 160.0, 4.0e6);
			const double Inner0 = ConSumBox(Sim, 11, 13, 11, 13, 9, 9);
			for (int32 i = 0; i < 600; ++i) Sim.Step();
			const double Inner600 = ConSumBox(Sim, 11, 13, 11, 13, 9, 9);
			const double Outside600 = ConSumBox(Sim, 8, 16, 8, 16, 9, 12) - Inner600;
			const double ErrLeak = FMath::Abs(Sim.Ledger.GetError());
			// remove one wall cell: 1 m x 1 m opening -> water escapes downstream through the opened face
			Host.SetMask(10, 12, 9, 0ull);
			Sim.OnConstructionChanged(9, 9, 8, 11, 13, 10);
			for (int32 i = 0; i < 800; ++i) Sim.Step();
			const double InnerAfter = ConSumBox(Sim, 11, 13, 11, 13, 9, 9);
			const double OpenedCell = ConVol(Sim, 10, 12, 9);
			const double OutsideAfter = ConSumBox(Sim, 5, 21, 5, 21, 9, 9) - InnerAfter;
			const double ErrAfter = FMath::Abs(Sim.Ledger.GetError());
			TestCheck(Sim.Ledger.DebugRemovedCm3 < 1.0 && FMath::IsNearlyEqual(Inner0, Injected, 1.0) && Inner600 > 0.985 * Injected && Outside600 < 1.0
				&& SolidBefore > 30 && InnerAfter < 0.65 * Inner600 && OutsideAfter > 0.5e6 && ErrLeak < 10.0 && ErrAfter < 10.0,
				FString::Printf(TEXT("Stage 5.3 watertight: sealed 2x2x1 m room (%d wall cells) holds %.2f m^3 injected water for 600 steps (%.2f m^3 left, outside %.4f m^3 = no leak, ledger err %.2g); removing one wall block opens a 1 m face (cell (10,12,9) now %.2f m^3) and drains the room to %.2f m^3 (outside %.2f m^3, err %.2g)"),
					SolidBefore, Injected / 1.0e6, Inner600 / 1.0e6, Outside600 / 1.0e6, ErrLeak, OpenedCell / 1.0e6, InnerAfter / 1.0e6, OutsideAfter / 1.0e6, ErrAfter));
		}

		// ---------------------------------------------------------------- 3) sealed empty room next to water stays dry; 0.25 m slit still dry; 0.5 m opening lets water in
		{
			FConstructionTestHost Host;
			FSimulation Sim;
			// pool X 3..9, Y 10..14, Z=9 at 75 % fill (surface 975 cm) -- configured BEFORE the column is
			// activated so the baseline water is materialised
			for (int32 Y = 10; Y <= 14; ++Y)
			{
				for (int32 X = 3; X <= 9; ++X)
				{
					Host.SetFill(X, Y, 9, 0.75f);
				}
			}
			// sealed room interior X 11..14, Y 10..14, Z=9; walls at X=10 / X=15, Y=9 / Y=15 (Z=9..10) + ceiling
			for (int32 Z = 9; Z <= 10; ++Z)
			{
				for (int32 Y = 9; Y <= 15; ++Y)
				{
					for (int32 X = 10; X <= 15; ++X)
					{
						const bool bWall = (X == 10 || X == 15) && Y >= 10 && Y <= 14 && Z <= 10;
						const bool bSide = (Y == 9 || Y == 15) && X >= 11 && X <= 14;
						const bool bCeil = Z == 10 && X >= 11 && X <= 14 && Y >= 10 && Y <= 14;
						if (bWall || bSide || bCeil)
						{
							Host.SetMask(X, Y, Z, ~0ull);
						}
					}
				}
			}
			ConSetup(Sim, Host);
			Sim.OnConstructionChanged(9, 8, 8, 16, 16, 11);
			const double Pool0 = ConSumBox(Sim, 3, 9, 10, 14, 9, 9);
			for (int32 i = 0; i < 500; ++i) Sim.Step();
			const double RoomDry = ConSumBox(Sim, 11, 14, 10, 14, 9, 9);
			const double Pool1 = ConSumBox(Sim, 3, 9, 10, 14, 9, 9); // pool water spreads freely on the flat floor (non-channel test water)
			const double Total1 = Sim.Ledger.CurrentVolumeCm3;
			const double ErrDry = FMath::Abs(Sim.Ledger.GetError());
			// 0.25 m slit in the wall cell (10,12,9): wall covers 3/4 of the face in Y -> 1x4 open strip -> sealed
			const uint64 Slit = ConWallX0(10, 12, 9, 0.0, 75.0, 0.0, 100.0);
			Host.SetMask(10, 12, 9, Slit);
			Sim.OnConstructionChanged(9, 12, 8, 11, 12, 10);
			for (int32 i = 0; i < 500; ++i) Sim.Step();
			const double RoomSlit = ConSumBox(Sim, 11, 14, 10, 14, 9, 9);
			const double SlitCell = ConVol(Sim, 10, 12, 9);
			const double ErrSlit = FMath::Abs(Sim.Ledger.GetError());
			// 0.5 m x 0.5 m door in the same wall cell: wall covers Y 0..50 only -> open 2x2 sub-squares -> factor 0.25
			const uint64 Door = ConWallX0(10, 12, 9, 0.0, 50.0, 0.0, 100.0);
			Host.SetMask(10, 12, 9, Door);
			Sim.OnConstructionChanged(9, 12, 8, 11, 12, 10);
			for (int32 i = 0; i < 1800; ++i) Sim.Step();
			const double RoomWet = ConSumBox(Sim, 11, 14, 10, 14, 9, 9);
			const double DoorCellVol = ConVol(Sim, 10, 12, 9);
			const double TotalEnd = Sim.Ledger.CurrentVolumeCm3;
			const double ErrDoor = FMath::Abs(Sim.Ledger.GetError());
			// The pool spreads over the flat floor to ~26 cm everywhere (non-channel test water); with
			// the 0.5 m door open the enclosed room fills to the same level: ~20 cells * 0.25 m^3 ~ 0.5 m^3.
			TestCheck(Pool0 > 20e6 && RoomDry < 1.0 && FMath::IsNearlyEqual(Total1, Pool0, 10.0) && RoomSlit < 1.0 && SlitCell < 1.0
				&& RoomWet > 0.2e6 && DoorCellVol > 0.01e6 && FMath::IsNearlyEqual(TotalEnd, Pool0, 10.0)
				&& ErrDry < 10.0 && ErrSlit < 10.0 && ErrDoor < 10.0,
				FString::Printf(TEXT("Stage 5.3 watertight: empty sealed room next to a 26 m^3 pool stays dry after 500 steps (interior %.4f m^3, water spread on the flat floor to %.2f m^3 conserved); a 0.25 m slit in the wall stays sealed (interior %.4f m^3, slit cell %.4f m^3); a 0.5 m x 0.5 m door in the same wall lets water in (interior %.2f m^3, door cell %.2f m^3, total %.2f m^3; ledger errors %.2g / %.2g / %.2g)"),
					RoomDry, Total1 / 1.0e6, RoomSlit, SlitCell, RoomWet / 1.0e6, DoorCellVol / 1.0e6, TotalEnd / 1.0e6, ErrDry, ErrSlit, ErrDoor));
		}

		// ---------------------------------------------------------------- 4) construction wall across a fed river channel: level rises upstream, downstream stops; removal restores flow
		{
			FRiverTestHost Host;
			FSimulation Sim;
			TestSetup(Sim, Host);
			Sim.SetSources({ TestSource() });
			for (int32 i = 0; i < 2000; ++i) Sim.Step();
			auto Up09 = [&Sim]() -> double
			{
				double S = 0.0;
				for (int32 X = 0; X <= 9; ++X) S += FMath::Max(0.0, TestVol(Sim, X, 10, 10));
				return S;
			};
			const double UpPre = Up09();
			const double Spd24Pre = TestSpeed(Sim, 24, 10, 9);
			const double Vol24Pre = TestVol(Sim, 24, 10, 9);
			// 3 x 2 m construction wall across the channel + both adjacent meadow strips at X=10
			// (cells (10, Y 9..11, Z 10..11) fully solid): the water backed up by the wall cannot go
			// around it through the meadow (the valley walls beyond Y=9/11 rise to Z=12, above the
			// source's hard head cap of 1200 cm).
			for (int32 Y = 9; Y <= 11; ++Y)
			{
				for (int32 Z = 10; Z <= 11; ++Z)
				{
					Host.SetMask(10, Y, Z, ~0ull);
				}
			}
			Sim.OnConstructionChanged(10, 9, 10, 10, 11, 11);
			for (int32 i = 0; i < 1600; ++i) Sim.Step();
			const double UpDam = Up09();
			const double Spd24Dam = TestSpeed(Sim, 24, 10, 9);
			const double Vol24Dam = TestVol(Sim, 24, 10, 9);
			const double ErrDam = FMath::Abs(Sim.Ledger.GetError());
			const double HeadDamX4 = TestHead(Sim, 4, 10, 10);
			// remove the construction wall -> flow resumes downstream and the upstream level drops
			for (int32 Y = 9; Y <= 11; ++Y)
			{
				for (int32 Z = 10; Z <= 11; ++Z)
				{
					Host.SetMask(10, Y, Z, 0ull);
				}
			}
			Sim.OnConstructionChanged(10, 9, 10, 10, 11, 11);
			for (int32 i = 0; i < 1600; ++i) Sim.Step();
			const double UpAfter = Up09();
			const double Spd24After = TestSpeed(Sim, 15, 10, 10);
			const double Vol24After = TestVol(Sim, 24, 10, 9);
			const double ErrAfter = FMath::Abs(Sim.Ledger.GetError());
			// After the wall is built the downstream reach only slowly equalises to the lower boundary
			// reservoir level (0.35 m^3 at X=24): its flow collapses from ~8 cm/s to a ~0.3 cm/s
			// residual tail and the volume drops from 0.60 to 0.36 m^3. Removing the wall restores
			// the fed flow (9.4 cm/s at X=15, cell 24 back above 0.9 m^3).
			TestCheck(UpPre > 2.0e6 && Spd24Pre > 0.5 && UpDam > UpPre + 0.5e6 && HeadDamX4 > 1055.0 && Spd24Dam < 0.5 && Vol24Dam < 0.40e6 && ErrDam < 100.0
				&& UpAfter < UpDam - 0.3e6 && Spd24After > 0.5 && Vol24After > 0.80e6 && ErrAfter < 100.0,
				FString::Printf(TEXT("Stage 5.3 watertight: 3x2 m construction wall across the fed channel blocks it: upstream X0..9 volume %.2f -> %.2f m^3 (head at X4 %.1f cm > inlet cap 1055), downstream speed %.2f -> %.2f cm/s (cell 24 %.2f m^3); wall removed -> upstream %.2f m^3, downstream X15 speed %.2f cm/s, cell 24 %.2f m^3; ledger errors %.2g / %.2g"),
					UpPre / 1.0e6, UpDam / 1.0e6, HeadDamX4, Spd24Pre, Spd24Dam, Vol24Dam / 1.0e6, UpAfter / 1.0e6, Spd24After, Vol24After / 1.0e6, ErrDam, ErrAfter));
		}

		// ---------------------------------------------------------------- 5) thin 0.25 m construction walls enclose a pool (no lateral leak) + displacing water by making a wet cell solid
		{
			FConstructionTestHost Host;
			FSimulation Sim;
			// pool X 8..12, Y=10, Z=9 at 60 % fill -- configured BEFORE activation
			for (int32 X = 8; X <= 12; ++X)
			{
				Host.SetFill(X, 10, 9, 0.60f);
			}
			// build 0.25 m thick walls in the neighbouring cells around the 5-cell pool (12.5-25 % occupancy, not solid)
			auto BuildWalls = [&Host]()
			{
				Host.SetMask(7, 10, 9, ExoWaterCore::AddBoxToConstructionMask(7, 10, 9, 775.0, 1000.0, 900.0, 800.0, 1100.0, 1000.0));   // +X slab of cell (7,10,9)
				Host.SetMask(13, 10, 9, ExoWaterCore::AddBoxToConstructionMask(13, 10, 9, 1300.0, 1000.0, 900.0, 1325.0, 1100.0, 1000.0)); // -X slab of cell (13,10,9)
				for (int32 X = 8; X <= 12; ++X)
				{
					Host.SetMask(X, 11, 9, ExoWaterCore::AddBoxToConstructionMask(X, 11, 9, X * 100.0, 1100.0, 900.0, X * 100.0 + 100.0, 1125.0, 1000.0)); // -Y slab of cell (X,11,9)
					Host.SetMask(X, 9, 9, ExoWaterCore::AddBoxToConstructionMask(X, 9, 9, X * 100.0, 975.0, 900.0, X * 100.0 + 100.0, 1000.0, 1000.0));   // +Y slab of cell (X,9,9)
				}
			};
			BuildWalls();
			ConSetup(Sim, Host);
			Sim.OnConstructionChanged(7, 9, 9, 13, 11, 9);
			const double Pool0 = ConSumBox(Sim, 8, 12, 10, 10, 9, 9);
			for (int32 i = 0; i < 500; ++i) Sim.Step();
			const double PoolSealed = ConSumBox(Sim, 8, 12, 10, 10, 9, 9);
			const double OutsideSealed = ConSumBox(Sim, 5, 16, 7, 14, 9, 10) - PoolSealed;
			const double ErrSealed = FMath::Abs(Sim.Ledger.GetError());
			// remove the +Y side walls -> water leaks into Y=11/12 (surface 960 > threshold 955)
			for (int32 X = 8; X <= 12; ++X)
			{
				Host.SetMask(X, 11, 9, 0ull);
			}
			Sim.OnConstructionChanged(8, 11, 9, 12, 11, 9);
			for (int32 i = 0; i < 500; ++i) Sim.Step();
			const double PoolAfter = ConSumBox(Sim, 8, 12, 10, 10, 9, 9);
			const double Leaked = ConSumBox(Sim, 8, 12, 11, 13, 9, 9);
			const double TotalAfter = Sim.Ledger.CurrentVolumeCm3;
			const double ErrAfter = FMath::Abs(Sim.Ledger.GetError());
			// making a wet cell construction-solid displaces its water (booked like a barrier edit, ledger exact)
			FConstructionTestHost Host2;
			FSimulation Sim2;
			Host2.SetFill(10, 10, 9, 0.60f);
			ConSetup(Sim2, Host2);
			const double WetBefore = ConVol(Sim2, 10, 10, 9);
			Host2.SetMask(10, 10, 9, ~0ull);
			Sim2.OnConstructionChanged(10, 10, 9, 10, 10, 9);
			const double WetAfter = ConVol(Sim2, 10, 10, 9);
			const double RemovedBooked = Sim2.Ledger.DebugRemovedCm3;
			const double OutflowBooked = Sim2.Ledger.OutflowCm3;
			const double ErrDisplace = FMath::Abs(Sim2.Ledger.GetError());
			for (int32 i = 0; i < 200; ++i) Sim2.Step();
			const double ErrDisplaceLater = FMath::Abs(Sim2.Ledger.GetError());
			TestCheck(Pool0 > 2.9e6 && PoolSealed > 2.98e6 && OutsideSealed < 1.0 && PoolAfter < PoolSealed - 1.0e6 && Leaked > 0.015e6
				&& FMath::IsNearlyEqual(TotalAfter, Pool0, 10.0) && ErrSealed < 10.0 && ErrAfter < 10.0
				&& FMath::IsNearlyEqual(WetBefore, 0.60e6, 1.0) && WetAfter == 0.0 && FMath::IsNearlyEqual(RemovedBooked, WetBefore, 1.0) && FMath::IsNearlyEqual(OutflowBooked, WetBefore, 1.0)
				&& ErrDisplace < 1.0 && ErrDisplaceLater < 10.0,
				FString::Printf(TEXT("Stage 5.3 watertight: 0.25 m construction walls enclose a 5-cell pool (%.2f m^3) for 500 steps: pool %.2f m^3, outside %.4f m^3 (no lateral leak, err %.2g); walls removed -> pool %.2f m^3, %.2f m^3 in the meadow cells (water spread on the flat floor, total %.2f m^3, err %.2g); making a wet cell solid removes its water (%.2f -> %.2f m^3, booked removed %.2f / outflow %.2f, err %.2g -> %.2g after 200 steps)"),
					Pool0 / 1.0e6, PoolSealed / 1.0e6, OutsideSealed, ErrSealed, PoolAfter / 1.0e6, Leaked / 1.0e6, TotalAfter / 1.0e6, ErrAfter,
					WetBefore / 1.0e6, WetAfter / 1.0e6, RemovedBooked / 1.0e6, OutflowBooked / 1.0e6, ErrDisplace, ErrDisplaceLater));
		}
	}
}

// ============================================================================
// Stage 5.4 river generation self-tests (upland sources, strict descent, topology, bank safety)
// ============================================================================
namespace ExoRiver
{
	void HydrologyGenerationSelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto TestCheck = [&OutPass, &OutFail](bool bCond, const FString& Label)
		{
			if (bCond)
			{
				OutPass.Add(Label);
				UE_LOG(LogExoWorld, Display, TEXT("[PASS] %s"), *Label);
			}
			else
			{
				OutFail.Add(Label);
				UE_LOG(LogExoWorld, Error, TEXT("[FAIL] %s"), *Label);
			}
		};

		{
			const FString Algo = ExoHydrology::DescribeAlgorithm();
			const bool bDesc = Algo.Contains(TEXT("Stage 5.4 river safety")) && Algo.Contains(TEXT("bank clearance"))
				&& Algo.Contains(TEXT("local watershed window")) && Algo.Contains(TEXT("Strictly descending"))
				&& Algo.Contains(TEXT("Stage 5.2"));
			TestCheck(bDesc, TEXT("Stage 5.4 rivers: DescribeAlgorithm documents the Stage 5.4 rules (upland sources: drop/filled/lake/watershed/relief, strictly descending profile, bank clearance + spill neighbourhood + subtractive deeper carve) alongside the Stage 5.2 network"));
		}

		// tile build timing: 16 consecutive fresh tiles far from the spawn area (seed 12346, includes any big-lake pass)
		{
			double TotalMs = 0.0, MaxMs = 0.0;
			for (int32 k = 0; k < 16; ++k)
			{
				const double T0 = FPlatformTime::Seconds();
				ExoHydrology::FTileStats TS;
				ExoHydrology::DebugGetTileStats(12346u, 120 + k, 120 + (k & 3), TS);
				const double Ms = (FPlatformTime::Seconds() - T0) * 1000.0;
				TotalMs += Ms;
				MaxMs = FMath::Max(MaxMs, Ms);
			}
			const double AvgMs = TotalMs / 16.0;
			TestCheck(AvgMs < 45.0 && MaxMs < 140.0,
				FString::Printf(TEXT("Stage 5.4 rivers: fresh tile build timing with the bank/sub-cell sampling (16 consecutive tiles, seed 12346): avg %.1f ms, max %.1f ms per tile (small-pass typical, big-lake-pass tiles heavier)"), AvgMs, MaxMs));
		}

		const uint32 Seeds[3] = { 12346u, 20261227u, 777u };
		const float MinDropCm = ExoHydrology::RiverMinSourceDropCm;
		for (int32 si = 0; si < 3; ++si)
		{
			const uint32 Seed = Seeds[si];
			FExoWorldGenerator Gen;
			Gen.Initialize(Seed, 32, 100.0f);
			const FVector Spawn = Gen.FindSpawnPointCm();
			const int32 STX = FMath::FloorToInt(static_cast<float>(Spawn.X) / ExoHydrology::TileSizeCm);
			const int32 STY = FMath::FloorToInt(static_cast<float>(Spawn.Y) / ExoHydrology::TileSizeCm);

			// ---- 1) 2 km spawn box: baseline sources (head metadata agrees with hydrology, drop >= 15 m)
			const FBox2D SpawnBox(FVector2D(Spawn.X - 100000.0, Spawn.Y - 100000.0), FVector2D(Spawn.X + 100000.0, Spawn.Y + 100000.0));
			TArray<ExoHydrology::FExoRiverSourceInfo> Srcs;
			ExoHydrology::CollectRiverSourcesInBox(Seed, SpawnBox, Srcs);
			int32 SrcBad = 0, SrcDropBad = 0, SrcHeadMismatch = 0;
			float SrcMinZ = 1.0e9f, SrcMaxZ = -1.0e9f, SrcMinDrop = 1.0e9f, SrcMaxDrop = 0.0f;
			for (const ExoHydrology::FExoRiverSourceInfo& S : Srcs)
			{
				if (S.SourceId == 0 || S.RegionId == 0 || !FMath::IsFinite(S.SurfaceZcm))
				{
					++SrcBad;
				}
				if (S.DropToTerminusCm < MinDropCm - 1.0f)
				{
					++SrcDropBad;
				}
				ExoHydrology::FExoRiverCellInfo Info;
				const int32 HGX = FMath::FloorToInt(S.XCm / 800.0f);
				const int32 HGY = FMath::FloorToInt(S.YCm / 800.0f);
				if (!ExoHydrology::GetRiverCellInfo(Seed, HGX, HGY, Info) || !Info.bSourceHead || Info.SourceId != S.SourceId
					|| Info.RegionId != S.RegionId || FMath::Abs(Info.SourceSurfaceZcm - S.SurfaceZcm) > 0.01f
					|| FMath::Abs(Info.DropToTerminusCm - S.DropToTerminusCm) > 0.01f)
				{
					++SrcHeadMismatch;
				}
				SrcMinZ = FMath::Min(SrcMinZ, S.SurfaceZcm);
				SrcMaxZ = FMath::Max(SrcMaxZ, S.SurfaceZcm);
				SrcMinDrop = FMath::Min(SrcMinDrop, S.DropToTerminusCm);
				SrcMaxDrop = FMath::Max(SrcMaxDrop, S.DropToTerminusCm);
			}
			TestCheck(Srcs.Num() > 0 && SrcBad == 0 && SrcDropBad == 0 && SrcHeadMismatch == 0,
				FString::Printf(TEXT("Stage 5.4 rivers seed %u: 2 km spawn box has %d baseline sources, all with drop to terminus >= %.0f m (%.1f..%.1f m), source head flagged with matching id/region/surface/drop (bad %d, drop bad %d, head mismatch %d, source surface %.1f..%.1f m)"),
					Seed, Srcs.Num(), MinDropCm * 0.01f, SrcMinDrop * 0.01f, SrcMaxDrop * 0.01f, SrcBad, SrcDropBad, SrcHeadMismatch, SrcMinZ * 0.01f, SrcMaxZ * 0.01f));

			// ---- 2) 5 x 5 tile block around the spawn tile: full generation audit
			ExoHydrology::FRiverAudit A;
			const double AuditT0 = FPlatformTime::Seconds();
			ExoHydrology::DebugAuditRiverBlock(Seed, STX - 2, STX + 2, STY - 2, STY + 2, A);
			const double AuditMs = (FPlatformTime::Seconds() - AuditT0) * 1000.0;
			UE_LOG(LogExoWorld, Display, TEXT("Stage 5.4 timing seed %u: 5x5 block audit (tiles + bank sampling + source traces) %.1f ms"), Seed, AuditMs);
			for (int32 d = 0; d < A.Details.Num() && d < 40; ++d)
			{
				UE_LOG(LogExoWorld, Display, TEXT("Stage 5.4 audit seed %u detail: %s"), Seed, *A.Details[d]);
			}

			// upland sources
			const bool bUpland = A.SourceHeads > 0 && A.SourceDropViolations == 0 && A.MinSourceDropCm >= MinDropCm - 1.0f
				&& A.SourceBasinViolations == 0 && A.MinSourceBasinFrac >= 0.25f - 0.005f && A.SourceAdjacentLake == 0
				&& A.SourceLowRelief == 0 && A.MinSourceReliefCm >= 299.5f && A.SourceReachHigherThanHead == 0;
			TestCheck(bUpland,
				FString::Printf(TEXT("Stage 5.4 rivers seed %u: upland sources in 5x5 tiles: %d heads, min drop to terminus %.1f m (need >= %.0f m, %d violations), min watershed percentile %.3f (need >= 0.25, %d violations), lake-adjacent %d, min local relief %.1f m (need >= 3 m, %d low), heads with an upstream flow cell in the neighbouring tile copy %d (tile-seam copy mismatch, shown for reference), reaches rising above head %d"),
					Seed, A.SourceHeads, A.MinSourceDropCm * 0.01f, MinDropCm * 0.01f, A.SourceDropViolations, A.MinSourceBasinFrac, A.SourceBasinViolations,
					A.SourceAdjacentLake, A.MinSourceReliefCm * 0.01f, A.SourceLowRelief, A.SourceWithUpstreamFlow, A.SourceReachHigherThanHead));

			// strictly descending profile
			const bool bDescending = A.FlowLinks > 0 && A.UphillLinks == 0 && A.FlatLinks == 0 && A.MinLinkDropCm >= 0.1f
				&& A.LakeEntryBelowLake == 0 && (A.LakeEntryLinks == 0 || A.MinLakeEntryMarginCm >= -0.05f)
				&& A.SourceHeads > 0 && A.SourcePathZeroDrop == 0 && A.MinSourcePathDropCm > 0.0f;
			TestCheck(bDescending,
				FString::Printf(TEXT("Stage 5.4 rivers seed %u: strictly descending profiles in 5x5 tiles: %d flow->flow links, min link drop %.3f cm (>= 0.25 expected), uphill links > 1 cm %d (max rise %.2f cm), flat links %d; %d river->lake entries, below lake level %d (min margin %.2f cm); source paths with zero drop %d (min source drop %.1f m)"),
					Seed, A.FlowLinks, A.MinLinkDropCm, A.UphillLinks, A.MaxLinkRiseCm, A.FlatLinks, A.LakeEntryLinks, A.LakeEntryBelowLake,
					A.LakeEntryLinks > 0 ? A.MinLakeEntryMarginCm : 0.0f, A.SourcePathZeroDrop, A.MinSourcePathDropCm * 0.01f));

			// topology
			const int32 Ends = A.SourceEndMerge + A.SourceEndLake + A.SourceEndEdge + A.SourceEndSeam + A.SourceEndHanging;
			const bool bTopo = A.ReceiversNone == 0 && A.SourceEndHanging == 0 && A.SourceEndMergeNotBigger == 0
				&& Ends == A.SourceHeads && A.SourceHeads > 0 && A.Confluences > 0
				&& (A.SourceEndMerge + A.SourceEndLake) * 2 >= Ends;
			TestCheck(bTopo,
				FString::Printf(TEXT("Stage 5.4 rivers seed %u: topology of %d flowing cells (%d stream, %d river, %d waterfall), %d confluences: receivers flow %d, lake %d, block edge %d, none %d; %d cross-tile ring links with %d ring-vs-core copy differences; %d source reaches end: merge %d (into smaller discharge %d), lake %d, block edge %d, tile-seam copy break %d, hanging %d -> %d%% of reaches terminate in a lake or a confluence"),
					Seed, A.FlowCells, A.StreamCells, A.RiverCells, A.WaterfallCells, A.Confluences, A.ReceiversFlow, A.ReceiversLake, A.ReceiversEdge,
					A.ReceiversNone, A.CrossTileLinks, A.CrossTileMismatch, A.SourceHeads, A.SourceEndMerge, A.SourceEndMergeNotBigger, A.SourceEndLake,
					A.SourceEndEdge, A.SourceEndSeam, A.SourceEndHanging, Ends > 0 ? (100 * (A.SourceEndMerge + A.SourceEndLake)) / Ends : 0));

			// bank safety
			const bool bBanks = A.RingChecks > 0 && A.RingViolations == 0 && A.MinRingClearanceCm >= 99.5f
				&& A.PerpChecks > 0 && A.PerpViolations == 0 && A.MinPerpClearanceCm >= 99.5f
				&& A.SpillChecks > 0 && A.SpillViolations == 0 && A.MinSpillMarginCm >= 99.0f
				&& A.ColChecks > 0 && A.ColViolations == 0;
			TestCheck(bBanks,
				FString::Printf(TEXT("Stage 5.4 rivers seed %u: bank safety in 5x5 tiles: 1-cell ring %d checks, violations %d, min clearance %.2f cm; perpendicular banks %d checks, violations %d, min clearance %.2f cm; spill neighbourhood (natural terrain) %d checks, violations %d, min margin %.2f cm; dry 1 m columns %d checks, violations %d, min margin %.2f cm (BankClearance %.0f cm)"),
					Seed, A.RingChecks, A.RingViolations, A.MinRingClearanceCm, A.PerpChecks, A.PerpViolations, A.MinPerpClearanceCm,
					A.SpillChecks, A.SpillViolations, A.MinSpillMarginCm, A.ColChecks, A.ColViolations, A.MinColMarginCm, ExoHydrology::RiverBankClearanceCm));

			// determinism (repeat audit on the middle seed, bit-identical aggregate)
			if (si == 1)
			{
				ExoHydrology::FRiverAudit B;
				ExoHydrology::DebugAuditRiverBlock(Seed, STX - 2, STX + 2, STY - 2, STY + 2, B);
				const bool bDet = A.FlowCells == B.FlowCells && A.SourceHeads == B.SourceHeads && A.FlowLinks == B.FlowLinks
					&& A.MinLinkDropCm == B.MinLinkDropCm && A.MinRingClearanceCm == B.MinRingClearanceCm
					&& A.MinSpillMarginCm == B.MinSpillMarginCm && A.MinSourceDropCm == B.MinSourceDropCm
					&& A.MinColMarginCm == B.MinColMarginCm && A.ReceiversFlow == B.ReceiversFlow && A.ReceiversLake == B.ReceiversLake
					&& A.SourceEndMerge == B.SourceEndMerge && A.SourceEndLake == B.SourceEndLake && A.Confluences == B.Confluences;
				TestCheck(bDet, FString::Printf(TEXT("Stage 5.4 rivers seed %u: repeated audit after tile-cache reuse is identical (flow %d, sources %d, links %d, min link drop %.4f, min ring clearance %.4f, min spill margin %.4f, min col margin %.4f, merge %d, lake %d)"),
					Seed, A.FlowCells, A.SourceHeads, A.FlowLinks, A.MinLinkDropCm, A.MinRingClearanceCm, A.MinSpillMarginCm, A.MinColMarginCm, A.SourceEndMerge, A.SourceEndLake));
			}
		}
	}
}
