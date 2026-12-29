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

	float ClampPower(float PowerM3s)
	{
		if (!FMath::IsFinite(PowerM3s))
		{
			return ExoRiver::DefaultSourcePowerM3s;
		}
		return FMath::Clamp(PowerM3s, ExoRiver::MinCustomSourcePowerM3s, ExoRiver::MaxCustomSourcePowerM3s);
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
		if (!Water.IsWorldInitialized() || !Water.IsAuthoritative())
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
		SaveRuntimeState(State);
		State.bDirty = true;
		RefreshRuntimeFeed(Water, State, true);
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
		NextCustomId = 1;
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
		TArray<TSharedPtr<FJsonValue>> Supp;
		TArray<int32> Ids = Save.SuppressedSourceIds;
		Ids.Sort();
		for (const int32 Id : Ids)
		{
			Supp.Add(MakeShared<FJsonValueNumber>(static_cast<double>(Id)));
		}
		Root->SetArrayField(TEXT("suppressed"), Supp);
		TArray<TSharedPtr<FJsonValue>> Customs;
		for (const FCustomSource& C : Save.CustomSources)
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
		if (!Root->TryGetNumberField(TEXT("seed"), SeedNum) || !FMath::IsFinite(SeedNum) || static_cast<uint32>(SeedNum) != ExpectedSeed)
		{
			return false; // foreign or missing seed
		}
		FRiverSourceSave Parsed;
		Parsed.Seed = ExpectedSeed;
		const TArray<TSharedPtr<FJsonValue>>* SuppPtr = nullptr;
		if (Root->TryGetArrayField(TEXT("suppressed"), SuppPtr) && SuppPtr)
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
					Parsed.SuppressedSourceIds.AddUnique(static_cast<int32>(Id64));
				}
			}
		}
		Parsed.SuppressedSourceIds.Sort();
		const TArray<TSharedPtr<FJsonValue>>* CustomPtr = nullptr;
		if (Root->TryGetArrayField(TEXT("custom"), CustomPtr) && CustomPtr)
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
				double X = 0.0, Y = 0.0, Z = 0.0, Power = DefaultSourcePowerM3s;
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
					Power = DefaultSourcePowerM3s;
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
				FCustomSource C;
				C.CustomId = Id;
				C.LocationCm = FVector(X, Y, Z);
				C.PowerM3s = ClampPower(static_cast<float>(Power));
				Parsed.CustomSources.Add(C);
			}
		}
		Parsed.CustomSources.Sort([](const FCustomSource& A, const FCustomSource& B) { return A.CustomId < B.CustomId; });
		OutSave = MoveTemp(Parsed);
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
		FRiverSourceSave Loaded;
		const FString Path = GetSavePath(State.SaveSlot);
		if (LoadFromFile(Path, Seed, Loaded))
		{
			State.Model.FromSave(Loaded);
			UE_LOG(LogExoWorld, Log, TEXT("ExoRiver: loaded %d suppressed baseline source(s) and %d custom source(s) from '%s' (seed %u)."),
				State.Model.SuppressedSourceIds.Num(), State.Model.CustomSources.Num(), *Path, Seed);
		}
		else
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoRiver: no rivers.exost for slot '%s' (seed %u); using the clean baseline source set."), *State.SaveSlot, Seed);
		}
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
		OutLog += FString::Printf(TEXT("ExoRiverSourceList: seed %u, slot %s, focus (%.0f, %.0f), active sources %d, custom %d, suppressed %d, baseline sources in %.0f m window %d."),
			Seed, *State->SaveSlot, Focus.X, Focus.Y, State->ActiveSources, State->Model.CustomSources.Num(), State->Model.SuppressedSourceIds.Num(), SourceWindowRadiusCm / 100.0f, Raw.Num());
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
			ExoHydrology::FExoRiverCellInfo SegProbe;
			bool bSegHasSource = false;
			if (Segs.Num() > 0)
			{
				const FVector2D Mid = (Segs[0].StartCm + Segs[0].EndCm) * 0.5;
				if (ExoHydrology::GetRiverCellInfo(Seed, FMath::FloorToInt(Mid.X / 800.0f), FMath::FloorToInt(Mid.Y / 800.0f), SegProbe))
				{
					bSegHasSource = SegProbe.SourceId != 0 && SegProbe.SourcePowerM3s > 0.0f && SegProbe.RegionId == Segs[0].RegionId;
				}
			}
			TestCheck(bSourceCellOk && bSegHasSource,
				FString::Printf(TEXT("Stage 5.2 rivers: source head cell and mist segment agree (head source #%d, power %.3f m^3/s, segment region %u matched %d, head cell matched %d)"),
					Srcs.Num() > 0 ? Srcs[0].SourceId : 0, Srcs.Num() > 0 ? Srcs[0].PowerM3s : 0.0f, Segs.Num() > 0 ? static_cast<uint32>(Segs[0].RegionId) : 0u, bSegHasSource ? 1 : 0, bSourceCellOk ? 1 : 0));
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
				&& Parsed.SuppressedSourceIds[1] == 987654 && Parsed.CustomSources.Num() == 2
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

		// ---------------------------------------------------------------- 9) algorithm description mentions the Stage 5.2 network
		{
			const FString Algo = ExoHydrology::DescribeAlgorithm();
			TestCheck(Algo.Contains(TEXT("Stage 5.2")) && Algo.Contains(TEXT("headwater")) && Algo.Contains(TEXT("CollectRiversInBox")),
				TEXT("Stage 5.2 rivers: DescribeAlgorithm documents the headwater source network, power model and CollectRiversInBox"));
		}
	}
}
