// Copyright Epic Games, Inc. All Rights Reserved.

#include "TreadNPRValidation.h"
#include "TreadBureauGameMode.h"
#include "TreadBureauGiant.h"
#include "TreadM1MatchController.h"
#include "TreadM3BoardPresenter.h"
#include "TreadNPRSubsystem.h"

#include "AnimationRuntime.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Animation/SkeletalMeshActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/LocalPlayer.h"
#include "EngineUtils.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/Texture.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "RHI.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UnrealClient.h"
#include "UObject/ConstructorHelpers.h"

#if WITH_EDITOR
#include "ShaderCompiler.h"
#endif

namespace TreadNprEvidence
{
	// Case-sensitive FString KeyFuncs for bone name map (mirrors Python dict)
	struct FCaseSensitiveKeyFuncs : TDefaultMapKeyFuncs<FString, int32, false>
	{
		static FORCEINLINE bool Matches(const FString& A, const FString& B) { return A.Equals(B, ESearchCase::CaseSensitive); }
		static FORCEINLINE uint32 GetKeyHash(const FString& Key) { return FCrc::StrCrc32(*Key); }
	};

	// Sample point offsets in head frame (radii)
	static const FVector CheekLeft(-0.30, -0.35, 0.80);
	static const FVector CheekRight(0.30, -0.35, 0.80);
	static const FVector HairTop(0.0, 0.90, 0.10);
	static const FVector HairLeft(-0.80, 0.40, 0.0);
	static const FVector HairRight(0.80, 0.40, 0.0);
	static const FVector Forehead(0.0, 0.35, 0.85);

	// World-to-screen projection
	static bool ProjectToScreen(APlayerController* PC, const FVector& WorldPos, FVector2D& OutScreen)
	{
		if (!PC) return false;
		return PC->ProjectWorldLocationToScreen(WorldPos, OutScreen, false);
	}

	// Strip leading digit prefix from bone name (e.g. "9.joint_Head" → "joint_Head")
	static FString StripDigitPrefix(const FString& Name)
	{
		int32 Dot = -1;
		if (Name.FindChar(TEXT('.'), Dot) && Dot > 0)
		{
			bool bAllDigits = true;
			for (int32 I = 0; I < Dot; ++I)
			{
				if (!FChar::IsDigit(Name[I]))
				{
					bAllDigits = false;
					break;
				}
			}
			if (bAllDigits) return Name.RightChop(Dot + 1);
		}
		return Name;
	}

	// Right-side names a left-side bone name may pair with (case-sensitive; Left/left/左 words, or one L/l letter).
	static TArray<FString> RightCandidates(const FString& Name)
	{
		TArray<FString> Out;
		static const TCHAR* const Words[][2] = { { TEXT("Left"), TEXT("Right") }, { TEXT("left"), TEXT("right") },
			{ TEXT("左"), TEXT("右") } };
		for (const auto& Pair : Words)
		{
			if (Name.Contains(Pair[0], ESearchCase::CaseSensitive))
			{
				Out.AddUnique(Name.Replace(Pair[0], Pair[1], ESearchCase::CaseSensitive));
			}
		}
		for (int32 I = 0; I < Name.Len(); ++I)
		{
			if (Name[I] == TEXT('L') || Name[I] == TEXT('l'))
			{
				FString Swapped = Name;
				Swapped[I] = Name[I] == TEXT('L') ? TEXT('R') : TEXT('r');
				Out.AddUnique(Swapped);
			}
		}
		return Out;
	}
}

// ========================================
// ATreadNPREvidence: Base script runner
// ========================================

ATreadNPREvidence::ATreadNPREvidence()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PostUpdateWork;
	PrimaryActorTick.bTickEvenWhenPaused = true;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void ATreadNPREvidence::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (bFinished) return;

	const float Dt = FMath::Max(0.0f, (float)FApp::GetDeltaTime());
	Clock += Dt;
	SinceShot += Dt;
	StepClock += Dt;
	PendingClock += Dt;
	TickFrames(Dt);

	if (Clock > TimeoutSec)
	{
		Errors.Add(FString::Printf(TEXT("Evidence timed out after %.1f s"), Clock));
		FinishNow();
		return;
	}

	if (!bBuilt)
	{
		bBuilt = true;
		FParse::Value(FCommandLine::Get(), TEXT("TreadNPRTag="), Tag, false);
		BuildScript();
	}

	for (int32 Guard = 0; Guard < 8 && !bFinished; ++Guard)
	{
		if (bAbort)
		{
			bAbort = false;
			Script.SetNum(StepIndex);
			OnAbort();
		}
		if (!Script.IsValidIndex(StepIndex))
		{
			FinishNow();
			return;
		}
		if (StepClock < Script[StepIndex].Wait) return;
		const TFunction<bool()> Run = Script[StepIndex].Run;
		if (Run && !Run()) return;
		++StepIndex;
		StepClock = 0.0f;
	}
}

void ATreadNPREvidence::Add(float Wait, TFunction<bool()> Run)
{
	FStep Step;
	Step.Wait = Wait;
	Step.Run = Run;
	Script.Add(Step);
}

void ATreadNPREvidence::AddWaitFor(const FString& What, float LimitSec, TFunction<bool()> Condition)
{
	Add(0.0f, [this, What, LimitSec, Condition]()
	{
		if (Condition()) return true;
		if (StepClock > LimitSec)
		{
			Errors.Add(FString::Printf(TEXT("Waited %.1f s for %s"), StepClock, *What));
			bAbort = true;
			return true;
		}
		return false;
	});
}

void ATreadNPREvidence::AddShot(float Wait, const FString& Name, bool bUi)
{
	Add(Wait, [this, Name, bUi]() { return ShootStep(Name, bUi); });
}

void ATreadNPREvidence::FinishNow()
{
	if (bFinished) return;
	bFinished = true;

	EndCamera();

	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("report"), ReportName);
	Json->SetStringField(TEXT("tag"), Tag);

	UWorld* World = GetWorld();
	if (World)
	{
		Json->SetStringField(TEXT("map"), World->GetMapName());
	}
	Json->SetNumberField(TEXT("seconds"), Clock);

	if (UGameViewportClient* Viewport = World ? World->GetGameViewport() : nullptr)
	{
		FIntPoint Size = Viewport->Viewport->GetSizeXY();
		TSharedRef<FJsonObject> ViewportJson = MakeShared<FJsonObject>();
		ViewportJson->SetNumberField(TEXT("w"), Size.X);
		ViewportJson->SetNumberField(TEXT("h"), Size.Y);
		Json->SetObjectField(TEXT("viewport"), ViewportJson);
	}

	WriteReport(Json);

	if (UTreadNPRSubsystem* Sub = World ? World->GetSubsystem<UTreadNPRSubsystem>() : nullptr)
	{
		TSharedPtr<FJsonObject> NprJson = NprStats();
		if (NprJson.IsValid())
		{
			Json->SetObjectField(TEXT("npr"), NprJson);
		}

		TSharedPtr<FJsonObject> MastersJson = Sub->MasterMaterialsJson();
		if (MastersJson.IsValid())
		{
			Json->SetObjectField(TEXT("masters"), MastersJson);
		}

		FVector LightDir = Sub->GetLightDir();
		TSharedRef<FJsonObject> LightJson = MakeShared<FJsonObject>();
		LightJson->SetNumberField(TEXT("x"), LightDir.X);
		LightJson->SetNumberField(TEXT("y"), LightDir.Y);
		LightJson->SetNumberField(TEXT("z"), LightDir.Z);
		Json->SetObjectField(TEXT("lightDir"), LightJson);
	}

	Json->SetArrayField(TEXT("shots"), ShotsJson);

	TArray<TSharedPtr<FJsonValue>> ErrorsJson;
	for (const FString& Err : Errors)
	{
		ErrorsJson.Add(MakeShared<FJsonValueString>(Err));
	}
	Json->SetArrayField(TEXT("errors"), ErrorsJson);
	Json->SetBoolField(TEXT("ok"), Errors.Num() == 0);

	FString OutputString;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&OutputString);
	FJsonSerializer::Serialize(Json, Writer);

	const FString Path = FPaths::ProjectSavedDir() / TEXT("Reports") / (ReportName + TEXT(".json"));
	FFileHelper::SaveStringToFile(OutputString, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

	UE_LOG(LogTemp, Log, TEXT("[NPR Evidence] Report saved: %s (ok=%d, shots=%d, errors=%d)"),
		*Path, Errors.Num() == 0 ? 1 : 0, ShotsJson.Num(), Errors.Num());

	// Only RequestExit in standalone game, never PIE
	if (World && World->WorldType == EWorldType::Game)
	{
		FGenericPlatformMisc::RequestExit(false);
	}
}

bool ATreadNPREvidence::BeginCamera(float FovDeg)
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (!PC) return false;

	if (!Camera.IsValid())
	{
		Camera = World->SpawnActor<ACameraActor>(FVector::ZeroVector, FRotator::ZeroRotator);
		if (!Camera.IsValid()) return false;
	}

	PreviousTarget = PC->GetViewTarget();
	bPreviousAutoCamera = PC->bAutoManageActiveCameraTarget;

	Camera->GetCameraComponent()->bConstrainAspectRatio = false;
	Camera->GetCameraComponent()->SetFieldOfView(FovDeg);
	CameraFov = FovDeg;

	PC->bAutoManageActiveCameraTarget = false;
	PC->SetViewTarget(Camera.Get());

	return true;
}

void ATreadNPREvidence::EndCamera()
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (!PC) return;

	if (PreviousTarget.IsValid())
	{
		PC->SetViewTarget(PreviousTarget.Get());
	}
	PC->bAutoManageActiveCameraTarget = bPreviousAutoCamera;

	if (Camera.IsValid())
	{
		Camera->Destroy();
		Camera.Reset();
	}
}

bool ATreadNPREvidence::MeasureCamera()
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (!PC || !Camera.IsValid()) return false;

	if (PC->GetViewTarget() != Camera.Get()) return false;
	if (FMath::Abs(PC->PlayerCameraManager->GetFOVAngle() - CameraFov) > 0.5f) return false;

	ULocalPlayer* LP = PC->GetLocalPlayer();
	if (!LP) return false;

	FSceneViewProjectionData ProjectionData;
	if (!LP->GetProjectionData(LP->ViewportClient->Viewport, ProjectionData, INDEX_NONE)) return false;

	const FMatrix& M = ProjectionData.ProjectionMatrix;
	if (M.M[0][0] <= 0.0 || M.M[1][1] <= 0.0) return false;

	TanHalfH = 1.0 / M.M[0][0];
	TanHalfV = 1.0 / M.M[1][1];

	return true;
}

void ATreadNPREvidence::FrameCamera(const FVector& Target, const FVector& Toward, float HalfSpanCm)
{
	if (!Camera.IsValid()) return;

	const float D = HalfSpanCm / TanHalfV;
	const FVector Eye = Target - Toward.GetSafeNormal() * D;
	const FRotator Rot = Toward.GetSafeNormal().ToOrientationRotator();

	Camera->SetActorLocation(Eye);
	Camera->SetActorRotation(Rot);
}

bool ATreadNPREvidence::ShootStep(const FString& Name, bool bUi, TFunction<TSharedPtr<FJsonObject>()> MakeEntry)
{
	if (PendingPath.IsEmpty())
	{
		// Start new shot
		const FString Dir = FPaths::ProjectSavedDir() / TEXT("Screenshots") / TEXT("NPR");
		IFileManager::Get().MakeDirectory(*Dir, true);

		PendingPath = Dir / (ShotPrefix + TEXT("_") + Name + TEXT(".png"));
		IFileManager::Get().Delete(*PendingPath);

		PendingEntry = MakeEntry ? MakeEntry() : MakeShared<FJsonObject>();
		PendingEntry->SetStringField(TEXT("name"), Name);
		PendingEntry->SetStringField(TEXT("file"), PendingPath);
		PendingEntry->SetBoolField(TEXT("ui"), bUi);
		PendingEntry->SetNumberField(TEXT("time"), Clock);

		TSharedPtr<FJsonObject> CamJson = CameraJson();
		if (CamJson.IsValid())
		{
			PendingEntry->SetObjectField(TEXT("camera"), CamJson);
		}

		FScreenshotRequest::RequestScreenshot(PendingPath, bUi, false, false, FIntRect(), true);
		SinceShot = 0.0f;
		PendingClock = 0.0f;
		PendingSeen = -1.0f;

		return false;
	}

	// Poll for file
	const int64 Size = IFileManager::Get().FileSize(*PendingPath);
	if (Size > 0)
	{
		if (PendingSeen < 0.0f)
		{
			PendingSeen = 0.0f;
		}
		else
		{
			PendingSeen += (float)FApp::GetDeltaTime();
		}

		if (PendingSeen >= 0.3f || PendingClock >= 8.0f)
		{
			// Stable or timed out
			PendingEntry->SetNumberField(TEXT("bytes"), Size);
			ShotsJson.Add(MakeShared<FJsonValueObject>(PendingEntry));

			PendingPath.Empty();
			PendingEntry.Reset();
			PendingClock = 0.0f;
			PendingSeen = -1.0f;

			return true;
		}
	}
	else if (PendingClock >= 8.0f)
	{
		// Give up
		Errors.Add(FString::Printf(TEXT("Screenshot %s timed out (no file after 8 s)"), *Name));

		PendingPath.Empty();
		PendingEntry.Reset();
		PendingClock = 0.0f;
		PendingSeen = -1.0f;

		return true;
	}

	return false;
}

TSharedRef<FJsonObject> ATreadNPREvidence::CameraJson() const
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	if (!Camera.IsValid()) return Json;

	FVector Loc = Camera->GetActorLocation();
	FRotator Rot = Camera->GetActorRotation();

	Json->SetNumberField(TEXT("x"), Loc.X);
	Json->SetNumberField(TEXT("y"), Loc.Y);
	Json->SetNumberField(TEXT("z"), Loc.Z);
	Json->SetNumberField(TEXT("pitch"), Rot.Pitch);
	Json->SetNumberField(TEXT("yaw"), Rot.Yaw);
	Json->SetNumberField(TEXT("fov"), CameraFov);

	return Json;
}

TSharedRef<FJsonObject> ATreadNPREvidence::FrameStats(const TArray<float>& FrameMs, const TArray<float>& GpuMs)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	if (FrameMs.Num() == 0) return Json;

	TArray<float> Sorted = FrameMs;
	Sorted.Sort();

	auto Percentile = [&Sorted](float P) -> float
	{
		const float Index = P * (Sorted.Num() - 1);
		const int32 Lo = FMath::FloorToInt(Index);
		const int32 Hi = FMath::CeilToInt(Index);
		if (Lo == Hi) return Sorted[Lo];
		const float Frac = Index - Lo;
		return FMath::Lerp(Sorted[Lo], Sorted[Hi], Frac);
	};

	const float P50 = Percentile(0.50f);
	const float P95 = Percentile(0.95f);
	const float P99 = Percentile(0.99f);

	Json->SetNumberField(TEXT("frames"), FrameMs.Num());
	Json->SetNumberField(TEXT("p50"), P50);
	Json->SetNumberField(TEXT("p95"), P95);
	Json->SetNumberField(TEXT("p99"), P99);
	Json->SetNumberField(TEXT("fps"), 1000.0f / P50);
	Json->SetNumberField(TEXT("fps1pc"), 1000.0f / P99);

	if (GpuMs.Num() > 0)
	{
		TArray<float> SortedGpu = GpuMs;
		SortedGpu.Sort();
		const float GpuP50 = SortedGpu[FMath::FloorToInt(0.50f * (SortedGpu.Num() - 1))];
		Json->SetNumberField(TEXT("gpuMs"), GpuP50);
	}

	return Json;
}

TSharedPtr<FJsonObject> ATreadNPREvidence::NprStats() const
{
	UWorld* World = GetWorld();
	UTreadNPRSubsystem* Sub = World ? World->GetSubsystem<UTreadNPRSubsystem>() : nullptr;
	if (!Sub) return nullptr;

	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();

	const FTreadNPRStats Stats = Sub->CollectStats();
	const int32 DefaultSlots = Stats.DefaultSlots;
	const int32 OtherSlots = Stats.OtherSlots;

	Json->SetNumberField(TEXT("defaultSlots"), DefaultSlots);
	Json->SetNumberField(TEXT("otherSlots"), OtherSlots);

	return Json;
}

bool ATreadNPREvidence::HeadOf(const FTreadNPRSubject& Subject, const USkeletalMeshComponent* Comp, FVector4& OutCentre,
	FVector& OutForward, FVector& OutUp) const
{
	if (!Comp) return false;

	UTreadNPRSubsystem::HeadAt(Comp, Subject.HeadIndex, Subject.LocalForward, Subject.LocalUp, Subject.MeshForward,
		Subject.HeightCm, OutCentre, OutForward, OutUp);

	return true;
}

TSharedRef<FJsonObject> ATreadNPREvidence::SampleEntry(const FTreadNPRSubject& Subject, const USkeletalMeshComponent* HeadComp) const
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	if (!HeadComp) return Json;

	APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
	if (!PC) return Json;

	FVector4 Centre;
	FVector Fwd, Up;
	if (!HeadOf(Subject, HeadComp, Centre, Fwd, Up)) return Json;

	const FVector Right = FVector::CrossProduct(Up, Fwd).GetSafeNormal();
	const float R = Centre.W;

	auto Sample = [&](const FVector& Offset) -> TSharedPtr<FJsonObject>
	{
		const FVector World = FVector(Centre) + Right*Offset.X*R + Up*Offset.Y*R + Fwd*Offset.Z*R;   // (right, up, forward)
		FVector2D Screen;
		if (TreadNprEvidence::ProjectToScreen(PC, World, Screen))
		{
			TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
			Obj->SetNumberField(TEXT("x"), Screen.X);
			Obj->SetNumberField(TEXT("y"), Screen.Y);
			return Obj;
		}
		return nullptr;
	};

	Json->SetObjectField(TEXT("cheekLeft"), Sample(TreadNprEvidence::CheekLeft));
	Json->SetObjectField(TEXT("cheekRight"), Sample(TreadNprEvidence::CheekRight));
	Json->SetObjectField(TEXT("hairTop"), Sample(TreadNprEvidence::HairTop));
	Json->SetObjectField(TEXT("hairLeft"), Sample(TreadNprEvidence::HairLeft));
	Json->SetObjectField(TEXT("hairRight"), Sample(TreadNprEvidence::HairRight));
	Json->SetObjectField(TEXT("forehead"), Sample(TreadNprEvidence::Forehead));

	// Background: middle of the left edge band (the lineup backdrop), viewport pixels.
	if (const ULocalPlayer* LP = PC->GetLocalPlayer())
	{
		if (LP->ViewportClient && LP->ViewportClient->Viewport)
		{
			const FIntPoint Size = LP->ViewportClient->Viewport->GetSizeXY();
			TSharedRef<FJsonObject> Bg = MakeShared<FJsonObject>();
			Bg->SetNumberField(TEXT("x"), Size.X * 0.06);
			Bg->SetNumberField(TEXT("y"), Size.Y * 0.50);
			Json->SetObjectField(TEXT("background"), Bg);
			Json->SetNumberField(TEXT("viewportX"), Size.X);
			Json->SetNumberField(TEXT("viewportY"), Size.Y);
		}
	}
	Json->SetNumberField(TEXT("headRadiusCm"), R);

	return Json;
}

void ATreadNPREvidence::FrameSubject(const FTreadNPRSubject& Subject, const USkeletalMeshComponent* HeadComp,
	float CentreFrac, float HalfFrac)
{
	// CentreFrac: frame centre as a fraction of the way from the feet (0) to the head centre (1).
	// HalfFrac: half the vertical span of the frame, in body heights (scaled with the component).
	if (!HeadComp || !Camera.IsValid()) return;

	FVector4 Centre;
	FVector Fwd, Up;
	if (!HeadOf(Subject, HeadComp, Centre, Fwd, Up)) return;

	const FVector Head(Centre);
	const float H = Centre.W / 0.075f;   // head radius is 0.075 of the (scaled) height
	const FVector Feet(Head.X, Head.Y, HeadComp->GetComponentLocation().Z);
	const FVector Target = Feet + (Head - Feet) * CentreFrac;
	FVector Facing(Fwd.X, Fwd.Y, 0.0);
	if (!Facing.Normalize()) Facing = FVector(0.0, -1.0, 0.0);

	FrameCamera(Target, -Facing, H * HalfFrac);
}

// Static helpers

bool ATreadNPREvidence::LoadSubject(const FString& CharacterId, FTreadNPRSubject& Out, FString& OutError)
{
	const FString Path = FPaths::ProjectDir() / TEXT("Tools") / TEXT("npr") / TEXT("chars") / (CharacterId + TEXT(".json"));
	FString JsonString;
	if (!FFileHelper::LoadFileToString(JsonString, *Path))
	{
		OutError = FString::Printf(TEXT("Failed to load spec: %s"), *Path);
		return false;
	}

	TSharedPtr<FJsonObject> Json;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
	if (!FJsonSerializer::Deserialize(Reader, Json) || !Json.IsValid())
	{
		OutError = FString::Printf(TEXT("Failed to parse JSON: %s"), *Path);
		return false;
	}

	Out.CharacterId = CharacterId;
	Out.Tier = Json->GetStringField(TEXT("tier"));
	Out.Kind = Json->GetStringField(TEXT("kind"));

	const TArray<TSharedPtr<FJsonValue>>* MeshesArray = nullptr;
	if (Json->TryGetArrayField(TEXT("meshes"), MeshesArray))
	{
		for (const TSharedPtr<FJsonValue>& Val : *MeshesArray)
		{
			const TSharedPtr<FJsonObject>* MeshObj = nullptr;
			FString PackagePath;
			if (!Val->TryGetObject(MeshObj) || !(*MeshObj)->TryGetStringField(TEXT("path"), PackagePath)) continue;
			// Object path from the package path: /Game/X/SK_A -> /Game/X/SK_A.SK_A
			const FString ObjectPath = PackagePath.Contains(TEXT(".")) ? PackagePath
				: PackagePath + TEXT(".") + FPackageName::GetShortName(PackagePath);
			FString Role;
			(*MeshObj)->TryGetStringField(TEXT("role"), Role);
			if (Role == TEXT("body")) Out.MeshPaths.Insert(ObjectPath, 0);
			else Out.MeshPaths.Add(ObjectPath);
		}
	}

	Out.HeadBoneSpec = Json->GetStringField(TEXT("head"));

	// Height: the spec when it has one, else the body mesh bounds (caller); facing: always measured (caller).
	Out.HeightCm = 0.0f;
	Out.MeshForward = FVector::ZeroVector;
	if (Json->HasTypedField<EJson::Number>(TEXT("height_cm")))
	{
		Out.HeightCm = Json->GetNumberField(TEXT("height_cm"));
		Out.HeightFrom = TEXT("spec");
	}

	if (Out.MeshPaths.Num() == 0)
	{
		OutError = FString::Printf(TEXT("%s: no meshes in %s"), *CharacterId, *Path);
		return false;
	}
	const USkeletalMesh* Body = LoadObject<USkeletalMesh>(nullptr, *Out.MeshPaths[0]);
	if (!Body)
	{
		OutError = FString::Printf(TEXT("%s: failed to load %s"), *CharacterId, *Out.MeshPaths[0]);
		return false;
	}
	if (Out.HeightCm <= 0.0f)
	{
		const FBox B = Body->GetBounds().GetBox();
		Out.HeightCm = B.Max.Z - B.Min.Z;
		Out.HeightFrom = TEXT("bounds");
	}
	Out.MeshForward = MeasureForward(Body, Out.ForwardFrom);
	for (int32 MeshIdx = 0; MeshIdx < Out.MeshPaths.Num(); ++MeshIdx)
	{
		const USkeletalMesh* Mesh = MeshIdx == 0 ? Body : LoadObject<USkeletalMesh>(nullptr, *Out.MeshPaths[MeshIdx]);
		if (Mesh && ResolveHead(Out, Mesh, MeshIdx))
		{
			return true;
		}
	}
	OutError = FString::Printf(TEXT("%s: head bone %s not found"), *CharacterId, *Out.HeadBoneSpec);
	return false;
}

bool ATreadNPREvidence::ResolveHead(FTreadNPRSubject& Subject, const USkeletalMesh* Mesh, int32 MeshIndex)
{
	if (!Mesh) return false;

	// The importers turn '.' into '_' in bone names (VRM '23.joint_Head' -> '23_joint_Head').
	bool bFound = false;
	for (const FString& Candidate : { Subject.HeadBoneSpec, Subject.HeadBoneSpec.Replace(TEXT("."), TEXT("_")) })
	{
		Subject.HeadBone = FName(*Candidate);
		if (UTreadNPRSubsystem::HeadBasis(Mesh, Subject.HeadBone, Subject.MeshForward, Subject.HeadIndex,
			Subject.LocalForward, Subject.LocalUp))
		{
			bFound = true;
			break;
		}
	}
	if (!bFound)
	{
		return false;
	}

	Subject.HeadMesh = MeshIndex;
	return true;
}

FVector ATreadNPREvidence::MeasureForward(const USkeletalMesh* Mesh, FString& OutFrom)
{
	if (!Mesh)
	{
		OutFrom = TEXT("null_mesh");
		return FVector(0.0, -1.0, 0.0);
	}

	const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
	const int32 NumBones = Ref.GetNum();
	if (NumBones == 0)
	{
		OutFrom = TEXT("no_bones");
		return FVector(0.0, -1.0, 0.0);
	}

	// Build component-space ref pose
	TArray<FTransform> CS;
	CS.SetNum(NumBones);
	for (int32 I = 0; I < NumBones; ++I)
	{
		const FTransform& Local = Ref.GetRefBonePose()[I];
		const int32 ParentIndex = Ref.GetParentIndex(I);
		CS[I] = (ParentIndex != INDEX_NONE) ? Local * CS[ParentIndex] : Local;
	}

	// Build case-sensitive bone name map
	TMap<FString, int32, FDefaultSetAllocator, TreadNprEvidence::FCaseSensitiveKeyFuncs> NameMap;
	for (int32 I = 0; I < NumBones; ++I)
	{
		FString Name = TreadNprEvidence::StripDigitPrefix(Ref.GetBoneName(I).ToString());
		if (!NameMap.Contains(Name))
		{
			NameMap.Add(Name, I);
		}
	}

	// Find widest pair above 0.6*top
	const FBox Bounds = Mesh->GetBounds().GetBox();
	const float Top = Bounds.Max.Z;
	const float MinZ = 0.6f * Top;

	float BestSpread = 0.0f;
	FVector BestRight = FVector::ZeroVector;
	FString BestPair;

	for (const auto& Kv : NameMap)
	{
		const FString& LName = Kv.Key;
		const int32 LIndex = Kv.Value;
		for (const FString& RName : TreadNprEvidence::RightCandidates(LName))
		{
		const int32* RIndexPtr = NameMap.Find(RName);
		if (!RIndexPtr || *RIndexPtr == LIndex) continue;
		const int32 RIndex = *RIndexPtr;

		const FVector LPos = CS[LIndex].GetLocation();
		const FVector RPos = CS[RIndex].GetLocation();

		if (FMath::Min(LPos.Z, RPos.Z) < MinZ) continue;

		const FVector Delta = RPos - LPos;
		const float Spread = FMath::Sqrt(Delta.X*Delta.X + Delta.Y*Delta.Y);
		if (Spread > BestSpread)
		{
			BestSpread = Spread;
			BestRight = Delta;
			BestPair = LName + TEXT(":") + RName;
		}
		}
	}

	if (BestSpread < 1.0f)
	{
		OutFrom = TEXT("no_pairs_above_60pc");
		return FVector(0.0, -1.0, 0.0);
	}

	const float S = FMath::Sqrt(BestRight.X*BestRight.X + BestRight.Y*BestRight.Y);
	const FVector Fwd(BestRight.Y / S, -BestRight.X / S, 0.0);

	OutFrom = BestPair;
	return Fwd;
}

// ========================================
// ATreadNPRValidationGameMode
// ========================================

ATreadNPRValidationGameMode::ATreadNPRValidationGameMode()
{
	DefaultPawnClass = nullptr;
	PlayerControllerClass = APlayerController::StaticClass();
}

void ATreadNPRValidationGameMode::StartPlay()
{
	Super::StartPlay();

	UWorld* World = GetWorld();
	if (!World) return;

	FString Ids;
	const TCHAR* CmdLine = FCommandLine::Get();
	if (FParse::Value(CmdLine, TEXT("TreadNPRShots="), Ids, false) && !Ids.IsEmpty())
	{
		FString Tag = TEXT("after");
		FParse::Value(CmdLine, TEXT("TreadNPRTag="), Tag, false);

		if (ATreadNPRLineup* Lineup = World->SpawnActor<ATreadNPRLineup>())
		{
			Lineup->Tag = Tag;
			// Lineup will parse Ids from command line itself
		}
	}
}

// ========================================
// ATreadNPRLineup: Validation scene
// ========================================

void ATreadNPRLineup::BuildScript()
{
	// Parse -TreadNPRShots=<ids>
	FString IdsString;
	const TCHAR* CmdLine = FCommandLine::Get();
	if (!FParse::Value(CmdLine, TEXT("TreadNPRShots="), IdsString, false) || IdsString.IsEmpty())
	{
		Errors.Add(TEXT("No -TreadNPRShots= specified"));
		return;
	}

	TArray<FString> IdList;
	IdsString.ParseIntoArray(IdList, TEXT(","));
	if (IdList.Num() == 0)
	{
		Errors.Add(TEXT("Empty TreadNPRShots list"));
		return;
	}

	ReportName = TEXT("NPR_Lineup");
	ShotPrefix = TEXT("Lineup");

	// Wait for shaders
#if WITH_EDITOR
	AddWaitFor(TEXT("shaders"), 600.0f, []()
	{
		return GShaderCompilingManager && GShaderCompilingManager->GetNumRemainingJobs() == 0;
	});
#endif

	// Subjects load now: the per-subject steps below are built from them.
	for (const FString& Id : IdList)
	{
		FTreadNPRSubject Subject;
		FString Error;
		if (!LoadSubject(Id, Subject, Error))
		{
			Errors.Add(Error);
			continue;
		}
		Subjects.Add(Subject);
	}
	Add(0.0f, [this]() { return SpawnAll(); });

	// Wait 2s for settle
	Add(2.0f, []() { return true; });

	// Begin camera
	Add(0.0f, [this]() { return BeginCamera(30.0f); });

	// Wait for camera projection
	AddWaitFor(TEXT("camera projection"), 10.0f, [this]() { return MeasureCamera(); });

	// Per-subject shots
	for (int32 I = 0; I < Subjects.Num(); ++I)
	{
		const FTreadNPRSubject& Subject = Subjects[I];

		// Face
		Add(I == 0 ? 1.2f : 0.6f, [this, I]()
		{
			ShowOnly(I);
			if (Placed.IsValidIndex(I) && Placed[I].HeadComp.IsValid())
			{
				FrameSubject(Subjects[I], Placed[I].HeadComp.Get(), 0.98f, 0.15f);
			}
			return true;
		});
		auto SampleFn = [this, I]() -> TSharedPtr<FJsonObject>
		{
			if (!Placed.IsValidIndex(I) || !Placed[I].HeadComp.IsValid()) return nullptr;
			return SampleEntry(Subjects[I], Placed[I].HeadComp.Get());
		};
		Add(0.2f, [this, SampleFn, Subject]() { return ShootStep(Subject.CharacterId + TEXT("_face"), false, SampleFn); });

		// Half
		Add(0.0f, [this, I]()
		{
			if (Placed.IsValidIndex(I) && Placed[I].HeadComp.IsValid())
			{
				FrameSubject(Subjects[I], Placed[I].HeadComp.Get(), 0.78f, 0.33f);
			}
			return true;
		});
		Add(0.2f, [this, SampleFn, Subject]() { return ShootStep(Subject.CharacterId + TEXT("_half"), false, SampleFn); });

		// Full
		Add(0.0f, [this, I]()
		{
			if (Placed.IsValidIndex(I) && Placed[I].HeadComp.IsValid())
			{
				FrameSubject(Subjects[I], Placed[I].HeadComp.Get(), 0.53f, 0.58f);
			}
			return true;
		});

		Add(0.2f, [this, SampleFn, Subject]() { return ShootStep(Subject.CharacterId + TEXT("_full"), false, SampleFn); });
	}
}

bool ATreadNPRLineup::SpawnAll()
{
	UWorld* World = GetWorld();
	if (!World) return false;

	const int32 N = Subjects.Num();
	Placed.SetNum(N);   // index-aligned with Subjects; a failed spawn leaves an empty entry
	for (int32 I = 0; I < N; ++I)
	{
		FTreadNPRSubject& Subject = Subjects[I];
		if (Subject.MeshPaths.Num() == 0)
		{
			Errors.Add(FString::Printf(TEXT("%s: no meshes"), *Subject.CharacterId));
			continue;
		}

		const FString& BodyPath = Subject.MeshPaths[0];
		USkeletalMesh* BodyMesh = LoadObject<USkeletalMesh>(nullptr, *BodyPath);
		if (!BodyMesh)
		{
			Errors.Add(FString::Printf(TEXT("%s: failed to load %s"), *Subject.CharacterId, *BodyPath));
			continue;
		}

		// Height fallback
		if (Subject.HeightCm <= 0.0f)
		{
			const FBox B = BodyMesh->GetBounds().GetBox();
			Subject.HeightCm = (B.Max.Z - B.Min.Z);
			Subject.HeightFrom = TEXT("bounds");
		}

		// Measure forward
		if (Subject.MeshForward.IsNearlyZero())
		{
			Subject.MeshForward = MeasureForward(BodyMesh, Subject.ForwardFrom);
		}

		// Resolve head
		bool bHeadOk = false;
		for (int32 MeshIdx = 0; MeshIdx < Subject.MeshPaths.Num(); ++MeshIdx)
		{
			USkeletalMesh* Mesh = (MeshIdx == 0) ? BodyMesh : LoadObject<USkeletalMesh>(nullptr, *Subject.MeshPaths[MeshIdx]);
			if (Mesh && ResolveHead(Subject, Mesh, MeshIdx))
			{
				bHeadOk = true;
				break;
			}
		}
		if (!bHeadOk)
		{
			Errors.Add(FString::Printf(TEXT("%s: head bone %s not found"), *Subject.CharacterId, *Subject.HeadBoneSpec));
			continue;
		}

		// Spawn actor
		const float X = (I - (N - 1) * 0.5f) * 400.0f;
		const FVector Loc(X, 0.0f, 0.0f);

		// Yaw from mesh forward
		const float MeshYawRad = FMath::Atan2(Subject.MeshForward.Y, Subject.MeshForward.X);
		const float YawDeg = FMath::UnwindDegrees(-90.0f - FMath::RadiansToDegrees(MeshYawRad));
		const FRotator Rot(0.0f, YawDeg, 0.0f);

		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		ASkeletalMeshActor* Actor = World->SpawnActor<ASkeletalMeshActor>(Loc, Rot, Params);
		if (!Actor) continue;

		USkeletalMeshComponent* BodyComp = Actor->GetSkeletalMeshComponent();
		if (!BodyComp) continue;

		BodyComp->SetSkeletalMesh(BodyMesh);
		BodyComp->SetForcedLOD(1);
		BodyComp->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;

		// Idle animation
		// Same clip the board presenter plays: the character's own GP idle, the hero set for heroes.
		const FString SubjectIdlePath = Subject.Kind == TEXT("hero")
			? FString(TEXT("/Game/Tread/Characters/Clukay416/Anim/GP/A_GP_Idle.A_GP_Idle"))
			: FPackageName::GetLongPackagePath(Subject.MeshPaths[0]) + TEXT("/Anim/A_GP_Idle.A_GP_Idle");
		UAnimSequence* Idle = LoadObject<UAnimSequence>(nullptr, *SubjectIdlePath);
		if (!Idle)
		{
			Errors.Add(FString::Printf(TEXT("%s: idle clip %s missing"), *Subject.CharacterId, *SubjectIdlePath));
		}
		else
		{
			// Frozen 0.5 s into the idle (frame 0 of some GP clips is the bind pose), same pose every run.
			BodyComp->PlayAnimation(Idle, true);
			BodyComp->SetPosition(FMath::Min(0.5f, Idle->GetPlayLength() * 0.25f), false);
			BodyComp->SetPlayRate(0.0f);
		}

		// Face mesh for hero
		USkeletalMeshComponent* HeadComp = BodyComp;
		if (Subject.MeshPaths.Num() >= 2)
		{
			USkeletalMesh* FaceMesh = LoadObject<USkeletalMesh>(nullptr, *Subject.MeshPaths[1]);
			if (FaceMesh)
			{
				USkeletalMeshComponent* FaceComp = NewObject<USkeletalMeshComponent>(Actor);
				FaceComp->SetSkeletalMesh(FaceMesh);
				FaceComp->SetupAttachment(BodyComp);
				FaceComp->RegisterComponent();
				FaceComp->SetLeaderPoseComponent(BodyComp);
				Actor->AddInstanceComponent(FaceComp);

				if (Subject.HeadMesh == 1)
				{
					HeadComp = FaceComp;
				}
			}
		}

		FPlaced P;
		P.Actor = Actor;
		P.Body = BodyComp;
		P.HeadComp = HeadComp;
		P.Idle = SubjectIdlePath;
		P.Ground = Loc;
		P.Yaw = YawDeg;
		Placed[I] = P;

		// Diagnostic: -TreadNPRSwapTex=char_036:10_Hair_Back+|/Game/.../T_X puts that texture on the slot (runtime MID).
		FString SwapSpec;
		if (FParse::Value(FCommandLine::Get(), TEXT("TreadNPRSwapTex="), SwapSpec, false))
		{
			FString SwapId, SwapRest, SwapSlot, SwapTex;
			if (SwapSpec.Split(TEXT(":"), &SwapId, &SwapRest) && SwapId == Subject.CharacterId
				&& SwapRest.Split(TEXT("|"), &SwapSlot, &SwapTex))
			{
				const int32 Slot = BodyComp->GetMaterialIndex(FName(*SwapSlot));
				UTexture* Tex = LoadObject<UTexture>(nullptr, *SwapTex);
				UMaterialInstanceDynamic* Mid = Slot != INDEX_NONE && Tex ? BodyComp->CreateDynamicMaterialInstance(Slot) : nullptr;
				if (Mid) Mid->SetTextureParameterValue(TEXT("BaseTex"), Tex);
				UE_LOG(LogTemp, Log, TEXT("[NPR Evidence] swaptex %s slot %s -> %d tex %s mid %d"), *SwapId, *SwapSlot, Slot,
					Tex ? *Tex->GetName() : TEXT("null"), Mid ? 1 : 0);
			}
		}

		// Diagnostic: -TreadNPRHide=char_036:10_Hair_Back+|12_Hair_Bangs+ hides those slots on this run only.
		FString HideSpec;
		if (FParse::Value(FCommandLine::Get(), TEXT("TreadNPRHide="), HideSpec, false))
		{
			FString HideId, HideSlots;
			if (HideSpec.Split(TEXT(":"), &HideId, &HideSlots) && HideId == Subject.CharacterId)
			{
				UMaterialInterface* Hidden = LoadObject<UMaterialInterface>(nullptr,
					TEXT("/Game/Tread/Characters/Materials/M_MMD_Hidden.M_MMD_Hidden"));
				TArray<FString> SlotNames;
				HideSlots.ParseIntoArray(SlotNames, TEXT("|"));
				for (const FString& SlotName : SlotNames)
				{
					const int32 Slot = BodyComp->GetMaterialIndex(FName(*SlotName));
					if (Slot != INDEX_NONE && Hidden) BodyComp->SetMaterial(Slot, Hidden);
					UE_LOG(LogTemp, Log, TEXT("[NPR Evidence] hide %s slot %s -> %d"), *HideId, *SlotName, Slot);
				}
			}
		}
	}

	return true;
}

void ATreadNPRLineup::ShowOnly(int32 Index)
{
	for (int32 I = 0; I < Placed.Num(); ++I)
	{
		if (Placed[I].Actor.IsValid())
		{
			Placed[I].Actor->SetActorHiddenInGame(I != Index);
		}
	}
}

void ATreadNPRLineup::WriteReport(const TSharedRef<FJsonObject>& Json)
{
	TArray<TSharedPtr<FJsonValue>> SubjectsJson;
	for (const FTreadNPRSubject& S : Subjects)
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("id"), S.CharacterId);
		Obj->SetStringField(TEXT("tier"), S.Tier);
		Obj->SetStringField(TEXT("kind"), S.Kind);
		Obj->SetNumberField(TEXT("heightCm"), S.HeightCm);
		Obj->SetStringField(TEXT("heightFrom"), S.HeightFrom);
		Obj->SetStringField(TEXT("headBone"), S.HeadBoneSpec);
		Obj->SetNumberField(TEXT("headMesh"), S.HeadMesh);
		SubjectsJson.Add(MakeShared<FJsonValueObject>(Obj));
	}
	Json->SetArrayField(TEXT("subjects"), SubjectsJson);
}

// ========================================
// ATreadNPRMatchTest: M1 match fixture
// ========================================

void ATreadNPRMatchTest::BuildScript()
{
	// Parse Ids
	Ids.ParseIntoArray(IdList, TEXT(","));
	if (IdList.Num() == 0)
	{
		Errors.Add(TEXT("Empty Ids"));
		return;
	}

	for (const FString& Id : IdList)
	{
		FTreadNPRSubject Subject;
		FString Error;
		if (LoadSubject(Id, Subject, Error))
		{
			Subjects.Add(Subject);
		}
		else
		{
			Errors.Add(Error);
		}
	}

	ReportName = TEXT("NPR_Match");
	ShotPrefix = TEXT("Match");

	const TCHAR* CmdLine = FCommandLine::Get();
	FString RoundsStr;
	if (FParse::Value(CmdLine, TEXT("TreadNPRRounds="), RoundsStr))
	{
		MaxRounds = FCString::Atoi(*RoundsStr);
	}

	// Wait for Phase==Preparation and presenter
	AddWaitFor(TEXT("preparation phase"), 240.0f, [this]()
	{
		return Match() && Match()->GetPhase() == ETreadM1Phase::Preparation && Presenter();
	});

	// Wait for shaders
#if WITH_EDITOR
	AddWaitFor(TEXT("shaders"), 600.0f, []()
	{
		return GShaderCompilingManager && GShaderCompilingManager->GetNumRemainingJobs() == 0;
	});
#endif

	// Stock board
	Add(0.0f, [this]()
	{
		if (bStocked) return true;

		ATreadM1MatchController* M = Match();
		if (!M) return false;

		if (M->StockBoardForFixture(TEXT("P0"), IdList))
		{
			// Shorten prep to 300s for faster test
			bStocked = true;

			int32 DeployedCount = 0;
			for (const FTreadM1PlayerState& P : M->MatchState.Players)
			{
				if (P.PlayerId == TEXT("P0"))
				{
					DeployedCount = P.BoardUnits.Num();
					break;
				}
			}
			UE_LOG(LogTemp, Log, TEXT("[NPR MatchTest] Stocked P0 board: %d deployed"), DeployedCount);
		}
		return bStocked;
	});

	// Wait 2s
	Add(2.0f, []() { return true; });

	// Wait for units and resolve subjects
	AddWaitFor(TEXT("units spawned"), 30.0f, [this]()
	{
		for (FTreadNPRSubject& S : Subjects)
		{
			USkeletalMeshComponent* Body = FindUnit(S, false);
			if (!Body)
			{
				if (!MissingUnits.Contains(S.CharacterId))
				{
					MissingUnits.Add(S.CharacterId);
				}
			}
			else if (S.HeadMesh == INDEX_NONE)
			{
				// Resolve head from spawned mesh
				for (int32 MeshIdx = 0; MeshIdx < S.MeshPaths.Num(); ++MeshIdx)
				{
					USkeletalMeshComponent* Comp = (MeshIdx == 0) ? Body : FindUnit(S, MeshIdx == S.HeadMesh);
					if (Comp && ResolveHead(S, Comp->GetSkeletalMeshAsset(), MeshIdx))
					{
						break;
					}
				}
			}
		}

		// At least one unit found
		return Subjects.Num() > MissingUnits.Num();
	});

	// Prep board shots
	AddShot(0.0f, TEXT("prep_board"), false);
	AddShot(0.0f, TEXT("prep_board_ui"), true);

	// Begin camera for close-ups
	Add(0.0f, [this]() { return BeginCamera(30.0f); });
	AddWaitFor(TEXT("camera projection"), 10.0f, [this]() { return MeasureCamera(); });

	// Per-subject close-ups
	for (int32 I = 0; I < Subjects.Num(); ++I)
	{
		// Face
		Add(0.0f, [this, I]() { return PlaceCloseUp(I); });
		AddShot(0.8f, Subjects[I].CharacterId + TEXT("_face"), false);

		// Full
		Add(0.0f, [this, I]()
		{
			if (CloseUpHead.IsValid())
			{
				FrameSubject(Subjects[I], CloseUpHead.Get(), 0.53f, 0.58f);
			}
			return true;
		});

		auto SampleFn = [this, I]() -> TSharedPtr<FJsonObject>
		{
			if (!CloseUpHead.IsValid()) return nullptr;
			return SampleEntry(Subjects[I], CloseUpHead.Get());
		};
		Add(0.6f, [this, SampleFn, I]()
		{
			const bool bDone = ShootStep(Subjects[I].CharacterId + TEXT("_full"), false, SampleFn);
			if (bDone) ReleaseCloseUp();
			return bDone;
		});
	}

	// End close-up camera
	Add(0.0f, [this]() { EndCamera(); return true; });

	// First round
	Add(0.0f, [this]() { AppendRound(true); return true; });
}

void ATreadNPRMatchTest::OnAbort()
{
	if (!bFinalAppended)
	{
		AppendFinal();
	}
}

void ATreadNPRMatchTest::AppendRound(bool bFirst)
{
	// Shorten prep: advance timer to ≤1s remaining
	Add(0.0f, [this]()
	{
		ATreadM1MatchController* M = Match();
		if (M)
		{
			// AdvancePreparationTimer by large amount to skip most of prep phase
			M->AdvancePreparationTimer(300.0f);
		}
		return true;
	});

	// Record round start
	Add(0.0f, [this]()
	{
		ATreadM1MatchController* M = Match();
		RoundAtStart = M ? M->MatchState.RoundIndex : 0;
		RoundBattleFrom = BattleMs.Num();
		RoundBattleGpuFrom = BattleGpu.Num();
		return true;
	});

	// Wait for Battle/Settlement/GameOver
	AddWaitFor(TEXT("battle phase"), 60.0f, [this]()
	{
		ATreadM1MatchController* M = Match();
		if (!M) return false;
		ETreadM1Phase P = M->GetPhase();
		return P == ETreadM1Phase::Battle || P == ETreadM1Phase::Settlement || P == ETreadM1Phase::GameOver;
	});

	// Battle shot at 6s
	Add(6.0f, [this, bFirst]()
	{
		ATreadM1MatchController* M = Match();
		if (M && M->GetPhase() == ETreadM1Phase::Battle)
		{
			const FString Name = FString::Printf(TEXT("battle_r%02d"), RoundAtStart + 1);
			AddShot(0.0f, Name, false);
			if (bFirst)
			{
				AddShot(0.0f, Name + TEXT("_ui"), true);
			}
		}
		return true;
	});

	// Wait for phase != Battle
	AddWaitFor(TEXT("battle end"), 300.0f, [this]()
	{
		ATreadM1MatchController* M = Match();
		return M && M->GetPhase() != ETreadM1Phase::Battle;
	});

	// Bookkeeping
	Add(0.0f, [this]()
	{
		++RoundsPlayed;

		TSharedRef<FJsonObject> RoundJson = MakeShared<FJsonObject>();
		RoundJson->SetNumberField(TEXT("round"), RoundAtStart + 1);
		const int32 From = FMath::Min(RoundBattleFrom, BattleMs.Num());
		const int32 GpuFrom = FMath::Min(RoundBattleGpuFrom, BattleGpu.Num());
		RoundJson->SetObjectField(TEXT("battle"), FrameStats(
			TArray<float>(BattleMs.GetData() + From, BattleMs.Num() - From),
			TArray<float>(BattleGpu.GetData() + GpuFrom, BattleGpu.Num() - GpuFrom)));
		RoundsJson.Add(MakeShared<FJsonValueObject>(RoundJson));

		return true;
	});

	// Decision: GameOver or next round
	Add(0.0f, [this]()
	{
		ATreadM1MatchController* M = Match();
		if (!M || M->GetPhase() == ETreadM1Phase::GameOver || RoundsPlayed >= MaxRounds)
		{
			AppendFinal();
		}
		else
		{
			// Advance
			Add(0.0f, [this]() { return Advance(); });
			// Wait for Preparation or GameOver
			AddWaitFor(TEXT("next preparation"), 120.0f, [this]()
			{
				ATreadM1MatchController* M = Match();
				if (!M) return false;
				ETreadM1Phase P = M->GetPhase();
				return P == ETreadM1Phase::Preparation || P == ETreadM1Phase::GameOver;
			});
			// Next round
			Add(0.0f, [this]() { AppendRound(false); return true; });
		}
		return true;
	});
}

void ATreadNPRMatchTest::AppendFinal()
{
	if (bFinalAppended) return;
	bFinalAppended = true;

	// Nothing to add, FinishNow will be called automatically
}

bool ATreadNPRMatchTest::Advance()
{
	ATreadM1MatchController* M = Match();
	if (!M) return false;

	if (M->GetPhase() == ETreadM1Phase::Settlement)
	{
		M->AdvanceToNextRound(FString::Printf(TEXT("NPR_advance_%d"), RoundsPlayed));
	}
	return true;
}

bool ATreadNPRMatchTest::PlaceCloseUp(int32 Index)
{
	ReleaseCloseUp();

	if (!Subjects.IsValidIndex(Index)) return false;
	const FTreadNPRSubject& S = Subjects[Index];

	ATreadM3BoardPresenter* P = Presenter();
	if (!P) return false;

	CloseUpBody = FindUnit(S, false);
	CloseUpHead = (S.HeadMesh == 0) ? CloseUpBody : FindUnit(S, true);

	if (CloseUpBody.IsValid())
	{
		CloseUpBody->bPauseAnims = true;
		CloseUpBody->SetPosition(0.0f, false);
	}

	if (CloseUpHead.IsValid())
	{
		FrameSubject(S, CloseUpHead.Get(), 1.0f, 0.13f);
	}

	return true;
}

void ATreadNPRMatchTest::ReleaseCloseUp()
{
	if (CloseUpBody.IsValid())
	{
		CloseUpBody->bPauseAnims = false;
	}
	CloseUpBody.Reset();
	CloseUpHead.Reset();
}

USkeletalMeshComponent* ATreadNPRMatchTest::FindUnit(const FTreadNPRSubject& Subject, bool bHeadMesh)
{
	ATreadM3BoardPresenter* P = Presenter();
	if (!P) return nullptr;

	const FString& TargetPath = bHeadMesh ? Subject.MeshPaths[Subject.HeadMesh] : Subject.MeshPaths[0];

	// Search all skeletal mesh components
	TArray<USkeletalMeshComponent*> Comps;
	P->GetComponents<USkeletalMeshComponent>(Comps);

	for (USkeletalMeshComponent* Comp : Comps)
	{
		if (!Comp || !Comp->GetSkeletalMeshAsset()) continue;
		FString AssetPath = Comp->GetSkeletalMeshAsset()->GetPathName();
		if (AssetPath == TargetPath)
		{
			return Comp;
		}
	}

	return nullptr;
}

void ATreadNPRMatchTest::TickFrames(float DeltaSeconds)
{
	if (!bStocked) return;
	if (SinceShot < 1.0f) return;

	AllMs.Add(DeltaSeconds * 1000.0f);

	const uint32 GpuCycles = RHIGetGPUFrameCycles(0);
	if (GpuCycles > 0)
	{
		AllGpu.Add(FPlatformTime::ToMilliseconds(GpuCycles));
	}

	// Battle frames: phase Battle, from 1 s after it began (the clock restarts every battle).
	ATreadM1MatchController* M = Match();
	if (M && M->GetPhase() == ETreadM1Phase::Battle)
	{
		BattleClock += DeltaSeconds;
	}
	else
	{
		BattleClock = 0.0f;
	}
	if (BattleClock > 1.0f)
	{
		BattleMs.Add(DeltaSeconds * 1000.0f);
		if (GpuCycles > 0)
		{
			BattleGpu.Add(FPlatformTime::ToMilliseconds(GpuCycles));
		}
	}
}

void ATreadNPRMatchTest::WriteReport(const TSharedRef<FJsonObject>& Json)
{
	Json->SetNumberField(TEXT("maxRounds"), MaxRounds);
	Json->SetNumberField(TEXT("roundsPlayed"), RoundsPlayed);

	TArray<TSharedPtr<FJsonValue>> MissingJson;
	for (const FString& Id : MissingUnits)
	{
		MissingJson.Add(MakeShared<FJsonValueString>(Id));
	}
	Json->SetArrayField(TEXT("missingUnits"), MissingJson);

	if (AllMs.Num() > 0)
	{
		Json->SetObjectField(TEXT("statsAll"), FrameStats(AllMs, AllGpu));
	}
	if (BattleMs.Num() > 0)
	{
		Json->SetObjectField(TEXT("statsBattle"), FrameStats(BattleMs, BattleGpu));
	}

	Json->SetArrayField(TEXT("rounds"), RoundsJson);
}

ATreadM1MatchController* ATreadNPRMatchTest::Match()
{
	if (CachedMatch.IsValid()) return CachedMatch.Get();

	UWorld* World = GetWorld();
	if (!World) return nullptr;

	for (TActorIterator<ATreadM1MatchController> It(World); It; ++It)
	{
		CachedMatch = *It;
		return CachedMatch.Get();
	}
	return nullptr;
}

ATreadM3BoardPresenter* ATreadNPRMatchTest::Presenter()
{
	if (CachedPresenter.IsValid()) return CachedPresenter.Get();

	UWorld* World = GetWorld();
	if (!World) return nullptr;

	for (TActorIterator<ATreadM3BoardPresenter> It(World); It; ++It)
	{
		CachedPresenter = *It;
		return CachedPresenter.Get();
	}
	return nullptr;
}

// ========================================
// ATreadNPRShot: M6 scene
// ========================================

void ATreadNPRShot::BuildScript()
{
	ReportName = TEXT("NPR_M6_Shot");
	ShotPrefix = TEXT("M6");

	// Wait for giant mesh and Clock >= 12
	AddWaitFor(TEXT("giant ready"), 180.0f, [this]()
	{
		ATreadBureauGiant* G = Giant();
		return G && G->GetMeshComponent() && G->GetMeshComponent()->GetSkeletalMeshAsset() && Clock >= 12.0f;
	});

	// Wait for shaders
#if WITH_EDITOR
	AddWaitFor(TEXT("shaders"), 600.0f, []()
	{
		return GShaderCompilingManager && GShaderCompilingManager->GetNumRemainingJobs() == 0;
	});
#endif

	// Load subject
	Add(0.0f, [this]()
	{
		FString Error;
		bSubjectOk = LoadSubject(TEXT("char_022"), Subject, Error);
		if (!bSubjectOk)
		{
			Errors.Add(Error);
		}
		return true;
	});

	// View shots
	AddShot(0.0f, ShotName + TEXT("_view"), false);
	AddShot(0.0f, ShotName + TEXT("_view_ui"), true);

	// Begin camera
	Add(0.0f, [this]() { return BeginCamera(40.0f); });
	AddWaitFor(TEXT("camera projection"), 10.0f, [this]() { return MeasureCamera(); });

	// Face
	Add(0.0f, [this]() { return FrameGiant(true); });

	auto FaceSampleFn = [this]() -> TSharedPtr<FJsonObject>
	{
		ATreadBureauGiant* G = Giant();
		if (!bSubjectOk || !G || !G->GetMeshComponent()) return nullptr;
		return SampleEntry(Subject, G->GetMeshComponent());
	};
	Add(1.0f, [this, FaceSampleFn]()
	{
		return ShootStep(ShotName + TEXT("_face"), false, FaceSampleFn);
	});

	// Full
	Add(0.0f, [this]() { return FrameGiant(false); });
	AddShot(1.0f, ShotName + TEXT("_full"), false);

	// End camera
	Add(0.0f, [this]() { EndCamera(); return true; });
}

ATreadBureauGiant* ATreadNPRShot::Giant() const
{
	UWorld* World = GetWorld();
	if (!World) return nullptr;

	ATreadBureauGameMode* GM = World->GetAuthGameMode<ATreadBureauGameMode>();
	return GM ? GM->GetGiant() : nullptr;
}

bool ATreadNPRShot::FrameGiant(bool bFace)
{
	ATreadBureauGiant* G = Giant();
	if (!bSubjectOk || !G || !G->GetMeshComponent()) return false;

	FrameSubject(Subject, G->GetMeshComponent(), bFace ? 1.0f : 0.53f, bFace ? 0.13f : 0.58f);
	return true;
}

void ATreadNPRShot::WriteReport(const TSharedRef<FJsonObject>& Json)
{
	Json->SetStringField(TEXT("shotName"), ShotName);
	Json->SetNumberField(TEXT("shotAt"), ShotAt);

	if (bSubjectOk)
	{
		TSharedRef<FJsonObject> SubjectJson = MakeShared<FJsonObject>();
		SubjectJson->SetStringField(TEXT("id"), Subject.CharacterId);
		SubjectJson->SetStringField(TEXT("tier"), Subject.Tier);
		SubjectJson->SetStringField(TEXT("kind"), Subject.Kind);
		SubjectJson->SetNumberField(TEXT("heightCm"), Subject.HeightCm);
		SubjectJson->SetStringField(TEXT("headBone"), Subject.HeadBoneSpec);
		Json->SetObjectField(TEXT("subject"), SubjectJson);
	}
}
