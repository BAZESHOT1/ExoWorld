#include "Trees/ExoTreePersistence.h"
#include "Trees/ExoTreeRegistry.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace ExoTreePersistence
{
	FString FileName()
	{
		return TEXT("trees.exot");
	}

	FString Serialize(uint32 Seed, const TArray<FExoTreeMod>& Records)
	{
		// Deterministic order: by TreeId.
		TArray<const FExoTreeMod*> Sorted;
		Sorted.Reserve(Records.Num());
		for (const FExoTreeMod& R : Records)
		{
			if (R.TreeId != 0 && R.State != EExoTreeState::Standing)
			{
				Sorted.Add(&R);
			}
		}
		Sorted.Sort([](const FExoTreeMod& A, const FExoTreeMod& B) { return A.TreeId < B.TreeId; });

		FString Out;
		Out.Reserve(96 + Sorted.Num() * 200);
		Out += FString::Printf(TEXT("EXOTREE 1 %u %d\n"), Seed, Sorted.Num());
		for (const FExoTreeMod* R : Sorted)
		{
			Out += FString::Printf(
				TEXT("R %016llx %u %u %.3f %.3f %u %.3f %.3f %.3f %d %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.6f %u %u %d\n"),
				static_cast<unsigned long long>(R->TreeId),
				static_cast<uint32>(R->Variant),
				static_cast<uint32>(R->State),
				R->Health, R->MaxHealth,
				static_cast<uint32>(R->Stage),
				R->HitZ, R->HitYaw, R->FallYaw,
				R->bHasRest ? 1 : 0,
				R->RestLoc.X, R->RestLoc.Y, R->RestLoc.Z,
				R->RestRot.Pitch, R->RestRot.Yaw, R->RestRot.Roll,
				R->BasePos.X, R->BasePos.Y, R->BasePos.Z,
				R->Yaw, R->Scale,
				static_cast<uint32>(R->LogsRemaining), static_cast<uint32>(R->LogsTotal), R->bPileLooted ? 1 : 0);
		}
		return Out;
	}

	bool Parse(const FString& Text, uint32 ExpectedSeed, TArray<FExoTreeMod>& OutRecords)
	{
		OutRecords.Reset();
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, false);
		if (Lines.Num() == 0)
		{
			return false;
		}

		bool bHeaderOk = false;
		TSet<uint64> SeenIds;
		for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
		{
			const FString Line = Lines[LineIndex].TrimStartAndEnd();
			if (Line.IsEmpty())
			{
				continue;
			}
			TArray<FString> Tokens;
			Line.ParseIntoArray(Tokens, TEXT(" "), true);
			if (Tokens.Num() == 0)
			{
				continue;
			}
			if (Tokens[0] == TEXT("EXOTREE"))
			{
				if (Tokens.Num() < 4 || Tokens[1] != TEXT("1"))
				{
					return false;
				}
				const uint32 FileSeed = static_cast<uint32>(FCString::Strtoui64(*Tokens[2], nullptr, 10));
				if (FileSeed != ExpectedSeed)
				{
					return false;
				}
				bHeaderOk = true;
				continue;
			}
			if (!bHeaderOk)
			{
				return false;
			}
			if (Tokens[0] != TEXT("R") || Tokens.Num() < 22)
			{
				continue; // malformed record line: skip
			}
			const uint64 TreeId = FCString::Strtoui64(*Tokens[1], nullptr, 16);
			const int32 Variant = FCString::Atoi(*Tokens[2]);
			const int32 State = FCString::Atoi(*Tokens[3]);
			const float Health = FCString::Atof(*Tokens[4]);
			const float MaxHealth = FCString::Atof(*Tokens[5]);
			const int32 Stage = FCString::Atoi(*Tokens[6]);
			const float HitZ = FCString::Atof(*Tokens[7]);
			const float HitYaw = FCString::Atof(*Tokens[8]);
			const float FallYaw = FCString::Atof(*Tokens[9]);
			const int32 HasRest = FCString::Atoi(*Tokens[10]);
			const float Rx = FCString::Atof(*Tokens[11]);
			const float Ry = FCString::Atof(*Tokens[12]);
			const float Rz = FCString::Atof(*Tokens[13]);
			const float RPitch = FCString::Atof(*Tokens[14]);
			const float RYaw = FCString::Atof(*Tokens[15]);
			const float RRoll = FCString::Atof(*Tokens[16]);
			const float Bx = FCString::Atof(*Tokens[17]);
			const float By = FCString::Atof(*Tokens[18]);
			const float Bz = FCString::Atof(*Tokens[19]);
			const float Yaw = FCString::Atof(*Tokens[20]);
			const float Scale = FCString::Atof(*Tokens[21]);

			if (TreeId == 0 || Variant < 0 || Variant >= FExoTreeRegistry::Num() || State < 0 || State > static_cast<int32>(EExoTreeState::Harvested))
			{
				continue;
			}
			if (State == static_cast<int32>(EExoTreeState::Standing) || State == static_cast<int32>(EExoTreeState::Falling))
			{
				continue;
			}
			if (!FMath::IsFinite(Health) || !FMath::IsFinite(MaxHealth) || !FMath::IsFinite(Bx) || !FMath::IsFinite(By) || !FMath::IsFinite(Bz) || !FMath::IsFinite(Scale))
			{
				continue;
			}
			if (SeenIds.Contains(TreeId))
			{
				continue;
			}
			SeenIds.Add(TreeId);

			FExoTreeMod M;
			M.TreeId = TreeId;
			M.Variant = static_cast<uint8>(FMath::Clamp(Variant, 0, FExoTreeRegistry::Num() - 1));
			M.State = static_cast<EExoTreeState>(State);
			M.MaxHealth = FMath::Max(MaxHealth, 1.0f);
			M.Health = FMath::Clamp(Health, 0.0f, M.MaxHealth);
			M.Stage = static_cast<uint8>(FMath::Clamp(Stage, 0, 4));
			M.HitZ = HitZ;
			M.HitYaw = HitYaw;
			M.FallYaw = FallYaw;
			M.bHasRest = HasRest != 0 && FMath::IsFinite(Rx) && FMath::IsFinite(Ry) && FMath::IsFinite(Rz) && FMath::IsFinite(RPitch) && FMath::IsFinite(RYaw) && FMath::IsFinite(RRoll);
			M.RestLoc = M.bHasRest ? FVector(Rx, Ry, Rz) : FVector::ZeroVector;
			M.RestRot = M.bHasRest ? FRotator(RPitch, RYaw, RRoll) : FRotator::ZeroRotator;
			M.BasePos = FVector(Bx, By, Bz);
			M.Yaw = Yaw;
			M.Scale = FMath::Clamp(Scale, 0.3f, 2.0f);
			// Optional harvest fields (appended in format revision 1.1; old records default to full logs).
			const int32 DefaultLogs = static_cast<int32>(FExoTreeRegistry::ComputeHarvestLogs(M.Variant, M.Scale));
			if (Tokens.Num() >= 25)
			{
				const int32 Rem = FCString::Atoi(*Tokens[22]);
				const int32 Tot = FCString::Atoi(*Tokens[23]);
				M.LogsTotal = static_cast<uint8>(FMath::Clamp(Tot, 0, 4));
				M.LogsRemaining = static_cast<uint8>(FMath::Clamp(Rem, 0, static_cast<int32>(M.LogsTotal)));
				M.bPileLooted = FCString::Atoi(*Tokens[24]) != 0;
			}
			else
			{
				M.LogsTotal = static_cast<uint8>(DefaultLogs);
				M.LogsRemaining = M.State == EExoTreeState::Harvested ? 0 : static_cast<uint8>(DefaultLogs);
				M.bPileLooted = M.State == EExoTreeState::Harvested ? false : false;
			}
			if (M.State == EExoTreeState::Harvested)
			{
				M.LogsRemaining = 0;
			}
			OutRecords.Add(M);
		}
		return bHeaderOk;
	}

	bool SaveToFile(const FString& Path, uint32 Seed, const TArray<FExoTreeMod>& Records)
	{
		const FString Text = Serialize(Seed, Records);
		return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	bool LoadFromFile(const FString& Path, uint32 ExpectedSeed, TArray<FExoTreeMod>& OutRecords)
	{
		OutRecords.Reset();
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *Path))
		{
			return false;
		}
		return Parse(Text, ExpectedSeed, OutRecords);
	}
}
