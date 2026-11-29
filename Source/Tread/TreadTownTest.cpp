#include "TreadTownTest.h"

#include "TreadBureauGameMode.h"
#include "TreadBureauGiant.h"
#include "TreadBuildingDestructionManager.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/World.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "EngineUtils.h"
#include "Components/StaticMeshComponent.h"
#include "GameFramework/PlayerController.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "HAL/PlatformFileManager.h"
#include "InputCoreTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "TimerManager.h"
#include "UnrealClient.h"

namespace
{
	constexpr float TownSettleSeconds = 1.5f;

	FString JsonEscape(const FString& In)
	{
		return In.Replace(TEXT("\\"), TEXT("\\\\")).Replace(TEXT("\""), TEXT("\\\""))
			.Replace(TEXT("\r"), TEXT("\\r")).Replace(TEXT("\n"), TEXT("\\n"));
	}
}

ATreadTownTest::ATreadTownTest()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup    = TG_PostUpdateWork;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

ATreadBureauGameMode* ATreadTownTest::GM() const
{
	return GetWorld() ? GetWorld()->GetAuthGameMode<ATreadBureauGameMode>() : nullptr;
}

ATreadBureauGiant* ATreadTownTest::Giant() const
{
	return GM() ? GM()->GetGiant() : nullptr;
}

ATreadBuildingDestructionManager* ATreadTownTest::DestructionManager() const
{
	if (!GetWorld()) return nullptr;
	for (TActorIterator<ATreadBuildingDestructionManager> It(GetWorld()); It; ++It)
		return *It;
	return nullptr;
}

bool ATreadTownTest::LoadLayout()
{
	Waypoints.Reset();
	CollapsePlots.Reset();

	const FString JsonPath = FPaths::ProjectContentDir() / TEXT("Data/Generated/M6_TownLayout.json");
	FString Raw;
	if (!FFileHelper::LoadFileToString(Raw, *JsonPath)) return false;

	TSharedPtr<FJsonObject> Root;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Raw);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid()) return false;

	// Named waypoints (town_approach, town_enter, town_midpoint, town_exit, corridor_end)
	const TSharedPtr<FJsonObject>* WptObj;
	if (Root->TryGetObjectField(TEXT("waypoints"), WptObj))
	{
		static const TCHAR* Names[] = {
			TEXT("town_approach"), TEXT("town_enter"),
			TEXT("town_midpoint"), TEXT("town_exit"), TEXT("corridor_end") };
		for (const TCHAR* N : Names)
		{
			const TSharedPtr<FJsonObject>* E;
			if ((*WptObj)->TryGetObjectField(N, E))
			{
				FWaypoint W;
				W.UE_X = (float)(*E)->GetNumberField(TEXT("x"));
				W.UE_Y = (float)(*E)->GetNumberField(TEXT("y"));
				W.UE_Z = (float)(*E)->GetNumberField(TEXT("z"));
				W.Name = N;
				Waypoints.Add(W);
			}
		}
	}

	// Collapsible plot positions
	const TArray<TSharedPtr<FJsonValue>>* PlotsArr;
	if (Root->TryGetArrayField(TEXT("town_plots"), PlotsArr))
	{
		for (const TSharedPtr<FJsonValue>& V : *PlotsArr)
		{
			const TSharedPtr<FJsonObject>& P = V->AsObject();
			if (!P.IsValid()) continue;
			bool bCollapse = false;
			P->TryGetBoolField(TEXT("collapse"), bCollapse);
			if (!bCollapse) continue;
			FPlotPos Pos;
			Pos.UE_X = (float)P->GetNumberField(TEXT("ue_x_cm"));
			Pos.UE_Y = (float)P->GetNumberField(TEXT("ue_y_cm"));
			Pos.UE_Z = (float)P->GetNumberField(TEXT("ue_z_cm"));
			CollapsePlots.Add(Pos);
		}
	}

	return Waypoints.Num() > 0;
}

void ATreadTownTest::BeginPlay()
{
	Super::BeginPlay();
	bAutoBalance = FParse::Param(FCommandLine::Get(), TEXT("TreadTownAutoBalance"));
	ResetHaulChallenges();

	Stages.Reset();
	if (Mode == TEXT("walk"))
	{
		Stages.Add(EStage::Setup);
		Stages.Add(EStage::GiantWalk);
		Stages.Add(EStage::Finish);
	}
	else if (Mode == TEXT("stomp"))
	{
		Stages.Add(EStage::Setup);
		Stages.Add(EStage::GiantStomp);
		Stages.Add(EStage::Finish);
	}
	else if (Mode == TEXT("fps"))
	{
		Stages.Add(EStage::Setup);
		Stages.Add(EStage::FPS);
		Stages.Add(EStage::Finish);
	}
	else // "all"
	{
		Stages.Add(EStage::Setup);
		Stages.Add(EStage::GiantWalk);
		Stages.Add(EStage::FPS);
		Stages.Add(EStage::Finish);
	}
}

void ATreadTownTest::Next()
{
	++StageIndex;
	StageClock = 0.0f;
	WptIdx     = 0;
	bGiantRouteStarted  = false;
	bGiantWasMoving     = false;
	bApproachShotTaken  = false;
	bSetupShotTaken     = false;
	bStompRouteStarted  = false;
	FpsFrames  = 0;
	FpsAccum   = 0.0f;
}

void ATreadTownTest::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (bFinished) return;
	TickFollowCamera(DeltaSeconds);
	UpdateCargoVisuals();
	Clock       += DeltaSeconds;

	if (StageIndex < 0) Next();

	if (!Stages.IsValidIndex(StageIndex)) { Finish(); return; }
	StageClock += DeltaSeconds;

	const EStage Stage = Stages[StageIndex];
	Frames++;
	FrameSeconds += DeltaSeconds;

	switch (Stage)
	{
	case EStage::Setup:
		if (StageClock >= TownSettleSeconds)
		{
			if (!LoadLayout())
			{
				Fail(TEXT("failed to load M6_TownLayout.json"));
				return;
			}
			Rows.Add(FString::Printf(TEXT("waypoints=%d collapse_plots=%d"),
				Waypoints.Num(), CollapsePlots.Num()));
			InitializeCargoVisuals();
			int32 CargoMeshesReady = 0;
			for (AStaticMeshActor* Cargo : CargoActors)
			{
				const UStaticMeshComponent* Mesh = Cargo ? Cargo->GetStaticMeshComponent() : nullptr;
				CargoMeshesReady += Mesh && CargoCube && Mesh->GetStaticMesh() == CargoCube ? 1 : 0;
			}
			Rows.Add(FString::Printf(TEXT("cargo_mesh_ready=%d/%d asset=%s"),
				CargoMeshesReady, CargoActors.Num(), CargoCube ? *CargoCube->GetPathName() : TEXT("missing")));
			if (CargoMeshesReady != 3)
			{
				Fail(TEXT("cargo mesh initialization failed"));
				return;
			}
			Next();
		}
		break;
	case EStage::GiantWalk:
		TickGiantWalk(DeltaSeconds);
		break;
	case EStage::GiantStomp:
		TickGiantStomp(DeltaSeconds);
		break;
	case EStage::FPS:
		TickFPS(DeltaSeconds);
		break;
	case EStage::Finish:
		Finish();
		break;
	}
}

void ATreadTownTest::TickFollowCamera(float DeltaSeconds)
{
	ATreadBureauGiant* G = Giant();
	APlayerController* PC = UGameplayStatics::GetPlayerController(this, 0);
	if (!G || !PC) return;
	if (!FollowCamera)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		FollowCamera = GetWorld()->SpawnActor<ACameraActor>(G->GetActorLocation(), FRotator::ZeroRotator, Params);
		if (!FollowCamera) return;
		FollowCamera->GetCameraComponent()->SetFieldOfView(68.0f);
		PC->bAutoManageActiveCameraTarget = false;
		PC->SetViewTarget(FollowCamera);
	}

	const FVector Forward = G->GetActorForwardVector().GetSafeNormal();
	const FVector Right = G->GetActorRightVector().GetSafeNormal();
	const FVector Aim = G->GetActorLocation() + Forward * 5000.0f + FVector(0.0f, 0.0f, 4500.0f);
	FVector Desired = G->GetActorLocation() - Forward * 16000.0f + Right * 5000.0f + FVector(0.0f, 0.0f, 6000.0f);

	FCollisionQueryParams Query(SCENE_QUERY_STAT(TownFollowCamera), false);
	Query.AddIgnoredActor(G);
	Query.AddIgnoredActor(this);
	FHitResult Hit;
	if (GetWorld()->LineTraceSingleByChannel(Hit, Aim, Desired, ECC_Visibility, Query))
	{
		const FVector Ray = (Desired - Aim).GetSafeNormal();
		Desired = Hit.Location - Ray * 3000.0f;
		if (FVector::DistSquared(Desired, Aim) < FMath::Square(9000.0f))
		{
			Desired = Aim - Forward * 9000.0f + FVector(0.0f, 0.0f, 6000.0f);
		}
	}

	const FRotator Look = (Aim - Desired).Rotation();
	if (!bFollowCameraInitialized)
	{
		FollowCamera->SetActorLocationAndRotation(Desired, Look);
		bFollowCameraInitialized = true;
	}
	else
	{
		const FVector Smoothed = FMath::VInterpTo(FollowCamera->GetActorLocation(), Desired, DeltaSeconds, 4.0f);
		const FRotator SmoothedRot = FMath::RInterpTo(FollowCamera->GetActorRotation(), Look, DeltaSeconds, 5.0f);
		FollowCamera->SetActorLocationAndRotation(Smoothed, SmoothedRot);
	}
}

void ATreadTownTest::InitializeCargoVisuals()
{
	CargoActors.Reset();
	CargoCube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	CargoMaterial = LoadObject<UMaterialInterface>(nullptr,
		TEXT("/Game/Tread/Town/Materials/M_Town_timber_frame.M_Town_timber_frame"));
	if (!CargoCube || !GetWorld())
	{
		UE_LOG(LogTemp, Error, TEXT("ATreadTownTest: cargo assets unavailable (cube=%s)"),
			CargoCube ? *CargoCube->GetPathName() : TEXT("missing"));
		return;
	}
	for (int32 Index = 0; Index < 3; ++Index)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AStaticMeshActor* Cargo = GetWorld()->SpawnActor<AStaticMeshActor>(
			FVector::ZeroVector, FRotator::ZeroRotator, Params);
		if (!Cargo) continue;
		UStaticMeshComponent* Mesh = Cargo->GetStaticMeshComponent();
		if (!Mesh) continue;
		Mesh->SetMobility(EComponentMobility::Movable);
		Mesh->SetStaticMesh(CargoCube);
		Mesh->SetWorldScale3D(FVector(8.0f, 5.0f, 8.0f));
		Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Mesh->SetSimulatePhysics(false);
		Mesh->SetVisibility(true, true);
		Mesh->SetHiddenInGame(false, true);
		if (CargoMaterial)
		{
			Mesh->SetMaterial(0, CargoMaterial);
		}
		Cargo->Tags.Add(FName(TEXT("M6TownCargo")));
#if WITH_EDITOR
		Cargo->SetActorLabel(FString::Printf(TEXT("Town_Cargo_%02d"), Index + 1));
#endif
		CargoActors.Add(Cargo);
	}
	UpdateCargoVisuals();
	UE_LOG(LogTemp, Display, TEXT("ATreadTownTest: cargo mesh %s assigned to %d actors"),
		*CargoCube->GetPathName(), CargoActors.Num());
}

void ATreadTownTest::UpdateCargoVisuals()
{
	ATreadBureauGiant* G = Giant();
	if (!G) return;
	const FVector Forward = G->GetActorForwardVector().GetSafeNormal();
	const FVector Right = G->GetActorRightVector().GetSafeNormal();
	for (int32 Index = 0; Index < CargoActors.Num(); ++Index)
	{
		AStaticMeshActor* Cargo = CargoActors[Index];
		if (!Cargo || Index >= CargoUnits) continue; // dropped boxes keep their world / physics trajectory
		UStaticMeshComponent* Mesh = Cargo->GetStaticMeshComponent();
		if (!Mesh) continue;
		if (CargoCube && Mesh->GetStaticMesh() != CargoCube)
		{
			Mesh->SetMobility(EComponentMobility::Movable);
			Mesh->SetStaticMesh(CargoCube);
			if (CargoMaterial) Mesh->SetMaterial(0, CargoMaterial);
			Mesh->SetVisibility(true, true);
			Mesh->SetHiddenInGame(false, true);
			UE_LOG(LogTemp, Warning, TEXT("ATreadTownTest: restored cargo mesh on %s (%s)"),
				*Cargo->GetName(), *CargoCube->GetPathName());
		}
		const float Side = (Index == 0 ? -1.0f : (Index == 1 ? 1.0f : 0.0f)) * 350.0f;
		const float Height = Index == 2 ? 6400.0f : 5600.0f;
		const FVector Location = G->GetActorLocation() - Forward * 1800.0f + Right * Side + FVector(0.0f, 0.0f, Height);
		Cargo->SetActorLocationAndRotation(Location, G->GetActorRotation());
	}
}

void ATreadTownTest::TickGiantWalk(float DeltaSeconds)
{
	ATreadBureauGiant* G = Giant();
	if (!G) { Fail(TEXT("no giant for walk test")); return; }

	if (StageClock > MaxWalkTimeSec)
	{
		Fail(TEXT("giant walk timed out"));
		return;
	}

	if (!bGiantRouteStarted)
	{
		if (Waypoints.Num() == 0) { Fail(TEXT("no waypoints")); return; }
		// Collapse town buildings during the actual uninterrupted corridor walk.
		if (ATreadBuildingDestructionManager* DM = DestructionManager())
		{
			G->OnFootfall = [this, DM, PreviousFoot = FVector::ZeroVector, bHasPreviousFoot = false](const FVector& At) mutable
			{
				// Source-rate locomotion can skip a sole transition during a frame hitch. Sweep the
				// missing contact path at half-stride intervals without enlarging the 40 m impact radius.
				const float GapCm = bHasPreviousFoot ? FVector::Dist2D(PreviousFoot, At) : 0.0f;
				const int32 Samples = bHasPreviousFoot ? FMath::Max(1, FMath::CeilToInt(GapCm / 3000.0f)) : 1;
				if (Samples > 1)
				{
					UE_LOG(LogTemp, Warning, TEXT("ATreadTownTest: bridged %.1f m footfall gap with %d samples"),
						GapCm / 100.0f, Samples);
				}
			for (int32 Sample = 1; Sample <= Samples; ++Sample)
			{
				const FVector Contact = bHasPreviousFoot
					? FMath::Lerp(PreviousFoot, At, static_cast<float>(Sample) / Samples)
					: At;
				StompCollapsed += DM->ApplyTrample(Contact, 40.0f, 1.0f, 90.0f);
			}
				PreviousFoot = At;
				bHasPreviousFoot = true;
			};
		}

		// Build a route: corridor start -> town -> full 4 km corridor end.
		TArray<FVector> Route;
		const float Z = G->GetActorLocation().Z;
		Route.Add(FVector(0.0f, 0.0f, Z));   // south entrance (Y=0)
		for (const FWaypoint& W : Waypoints)
			Route.Add(FVector(W.UE_X, W.UE_Y, Z));
		G->MoveAlong(Route, ETreadGiantGait::Walk);
		bGiantRouteStarted = true;
	}
	const float RouteX = G->GetActorLocation().X;
	const bool bMovingOutward = bHasLastRouteX && RouteX > LastRouteXcm;
	LastRouteXcm = RouteX;
	bHasLastRouteX = true;
	// The corridor centreline is UE Y=0; measure the giant root, not foot contact points.
	const float RouteLateralCm = G->GetActorLocation().Y;
	RouteLateralMaxAbsCm = FMath::Max(RouteLateralMaxAbsCm, FMath::Abs(RouteLateralCm));
	RouteLateralMinCm = RouteLateralSamples == 0 ? RouteLateralCm : FMath::Min(RouteLateralMinCm, RouteLateralCm);
	RouteLateralMaxCm = RouteLateralSamples == 0 ? RouteLateralCm : FMath::Max(RouteLateralMaxCm, RouteLateralCm);
	RouteLateralSumSqCm2 += static_cast<double>(RouteLateralCm) * static_cast<double>(RouteLateralCm);
	++RouteLateralSamples;
	// GetRouteIndex() advances from the home-to-gate leg (target 0) to the outward corridor (target 1).
	if (G->GetRouteIndex() > 0)
	{
		CorridorLateralMaxAbsCm = FMath::Max(CorridorLateralMaxAbsCm, FMath::Abs(RouteLateralCm));
		CorridorLateralMinCm = CorridorLateralSamples == 0 ? RouteLateralCm : FMath::Min(CorridorLateralMinCm, RouteLateralCm);
		CorridorLateralMaxCm = CorridorLateralSamples == 0 ? RouteLateralCm : FMath::Max(CorridorLateralMaxCm, RouteLateralCm);
		CorridorLateralSumSqCm2 += static_cast<double>(RouteLateralCm) * static_cast<double>(RouteLateralCm);
		++CorridorLateralSamples;
	}
	// Town main street occupies X=1.0-1.8 km; count only the outward pass, not the initial approach.
	if (G->GetRouteIndex() > 0 && bMovingOutward && RouteX >= 100000.0f && RouteX <= 180000.0f)
	{
		TownLateralMaxAbsCm = FMath::Max(TownLateralMaxAbsCm, FMath::Abs(RouteLateralCm));
		TownLateralMinCm = TownLateralSamples == 0 ? RouteLateralCm : FMath::Min(TownLateralMinCm, RouteLateralCm);
		TownLateralMaxCm = TownLateralSamples == 0 ? RouteLateralCm : FMath::Max(TownLateralMaxCm, RouteLateralCm);
		TownLateralSumSqCm2 += static_cast<double>(RouteLateralCm) * static_cast<double>(RouteLateralCm);
		++TownLateralSamples;
	}
	// Use one-way thresholds so a throttled PIE frame cannot jump over a narrow capture window.
	if (!bSetupShotTaken && RouteX >= 112500.0f)
	{
		Shot(TEXT("M6_Town_Setup"));
		bSetupShotTaken = true;
	}
	// Keep this separate from the town-enter window so two HighResShot requests do not share one frame.
	if (!bApproachShotTaken && RouteX >= 120000.0f)
	{
		Shot(TEXT("M6_Town_Approach"));
		bApproachShotTaken = true;
	}
	TickHaulChallenges(DeltaSeconds);

	const ETreadGiantPhase Phase = G->GetPhase();
	UpdateCargoVisuals();
	if (Phase != ETreadGiantPhase::Idle) bGiantWasMoving = true;
	if (bGiantWasMoving && Phase == ETreadGiantPhase::Idle)
	{
		RouteLateralEndAbsCm = FMath::Abs(RouteLateralCm);
	}

	// Take mid-street screenshots when giant approaches key waypoints
	if (bGiantWasMoving && WptIdx == 0)
	{
		for (const FWaypoint& W : Waypoints)
		{
			if (W.Name == TEXT("town_enter"))
			{
				if (FMath::Abs(G->GetActorLocation().X - W.UE_X) < 5000.0f)
				{
					Shot(TEXT("M6_Town_Enter"));
					WptIdx = 1;
				}
				break;
			}
		}
	}
	if (bGiantWasMoving && WptIdx == 1)
	{
		for (const FWaypoint& W : Waypoints)
		{
			if (W.Name == TEXT("town_midpoint"))
			{
				if (FMath::Abs(G->GetActorLocation().X - W.UE_X) < 5000.0f)
				{
					Shot(TEXT("M6_Town_Mid"));
					WptIdx = 2;
				}
				break;
			}
		}
	}
	if (bGiantWasMoving && WptIdx == 2)
	{
		for (const FWaypoint& W : Waypoints)
		{
			if (W.Name == TEXT("town_exit"))
			{
				if (FMath::Abs(G->GetActorLocation().X - W.UE_X) < 5000.0f)
				{
					Shot(TEXT("M6_Town_Exit"));
					WptIdx = 3;
				}
				break;
			}
		}
	}

	if (bGiantWasMoving && Phase == ETreadGiantPhase::Idle)
	{
		Shot(TEXT("M6_Town_End"));
		Rows.Add(FString::Printf(TEXT("walk=1 walk_time_s=%.1f"), StageClock));
		Rows.Add(FString::Printf(TEXT("stomp_collapsed=%d"), StompCollapsed));
		if (!bBalanceChallengeSeen || !bDropRiskSeen || bBalanceFell)
		{
			Fail(TEXT("haul challenge did not complete safely"));
			return;
		}
		if (StompCollapsed < 20)
		{
			Fail(FString::Printf(TEXT("corridor walk trampled only %d buildings, need %d"),
				StompCollapsed, MinCollapseRequired));
			return;
		}
		Rows.Add(FString::Printf(TEXT("haul_balance_seen=%d drop_risk_seen=%d cargo_drops=%d balance_peak=%.3f"),
			bBalanceChallengeSeen ? 1 : 0, bDropRiskSeen ? 1 : 0, CargoDrops, BalancePeak));
		Next();
	}
}

void ATreadTownTest::ResetHaulChallenges()
{
	BalanceX = 0.0f;
	BalanceY = 0.0f;
	BalancePeak = 0.0f;
	BalanceOverLimitSeconds = 0.0f;
	BalanceAfterDrop = 0.0f;
	BalanceStaggerCount = 0;
	CargoDrops = 0;
	CargoUnits = 3;
	bBalanceChallengeSeen = false;
	bDropRiskSeen = false;
	bBalanceFell = false;
	bStaggerLatched = false;
	bDropIssued = false;
}

void ATreadTownTest::DropCargo()
{
	if (CargoUnits <= 0 || bBalanceFell)
	{
		return;
	}
	--CargoUnits;
	++CargoDrops;
	BalanceX *= 0.35f;
	BalanceY *= 0.60f;
	BalanceAfterDrop = FMath::Sqrt(BalanceX * BalanceX + BalanceY * BalanceY);
	bDropIssued = true;
	const int32 DroppedIndex = CargoUnits;
	if (CargoActors.IsValidIndex(DroppedIndex))
	{
		if (AStaticMeshActor* Dropped = CargoActors[DroppedIndex])
		{
			if (UStaticMeshComponent* Mesh = Dropped->GetStaticMeshComponent())
			{
				Mesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
				Mesh->SetSimulatePhysics(true);
				Mesh->AddImpulse(-Giant()->GetActorForwardVector() * 800000.0f + FVector(0.0f, 0.0f, 150000.0f));
			}
		}
	}
	UpdateCargoVisuals();
	UE_LOG(LogTemp, Display, TEXT("ATreadTownTest: cargo drop %d, balance %.3f"), CargoDrops, BalanceAfterDrop);
}

void ATreadTownTest::TickHaulChallenges(float DeltaSeconds)
{
	ATreadBureauGiant* G = Giant();
	if (!G || DeltaSeconds <= 0.0f || bBalanceFell)
	{
		return;
	}

	const float DistanceM = G->GetActorLocation().X / 100.0f;
	// Keep these hazards long enough for player correction at source-rate locomotion (about 160 m/s).
	const bool bOnBalanceSlope = DistanceM >= 700.0f && DistanceM <= 1500.0f;
	const bool bOnDropRisk = DistanceM >= 1850.0f && DistanceM <= 2850.0f;
	if (!bOnBalanceSlope && !bOnDropRisk)
	{
		return;
	}

	if (bOnBalanceSlope)
	{
		bBalanceChallengeSeen = true;
		// A cross-slope pushes the normalized centre of mass forward; A/D counter-steer it.
		BalanceY += 0.24f * DeltaSeconds;
	}
	if (bOnDropRisk)
	{
		bDropRiskSeen = true;
		// The upper cargo tier shifts sideways on the rough section.
		BalanceX += (0.62f + 0.12f * FMath::Sin(DistanceM * 0.08f)) * DeltaSeconds;
	}

	APlayerController* PC = UGameplayStatics::GetPlayerController(this, 0);
	bool bLeft = PC && (PC->IsInputKeyDown(EKeys::A) || PC->IsInputKeyDown(EKeys::Left));
	bool bRight = PC && (PC->IsInputKeyDown(EKeys::D) || PC->IsInputKeyDown(EKeys::Right));
	bool bForward = PC && (PC->IsInputKeyDown(EKeys::W) || PC->IsInputKeyDown(EKeys::Up));
	bool bBack = PC && (PC->IsInputKeyDown(EKeys::S) || PC->IsInputKeyDown(EKeys::Down));
	bool bDrop = PC && PC->WasInputKeyJustPressed(EKeys::X);
	if (bAutoBalance)
	{
		// Acceptance runs use the same correction and drop path as the player, with a deterministic driver.
		bLeft = bLeft || BalanceX > 0.06f;
		bRight = bRight || BalanceX < -0.06f;
		bForward = bForward || BalanceY > 0.06f;
		bBack = bBack || BalanceY < -0.06f;
		bDrop = bDrop || (bOnDropRisk && !bDropIssued && DistanceM >= 2350.0f);
	}
	const float Correction = 0.95f * DeltaSeconds / (1.0f + 1.0f * 0.8f);
	if (bLeft) BalanceX -= Correction;
	if (bRight) BalanceX += Correction;
	if (bForward) BalanceY -= Correction;
	if (bBack) BalanceY += Correction;
	if (bDrop) DropCargo();

	// Return torque. The cargo tier makes the player's correction deliberately slower.
	const float Return = DeltaSeconds / (bOnDropRisk ? 3.5f : 1.2f);
	BalanceX -= BalanceX * FMath::Clamp(Return, 0.0f, 1.0f);
	BalanceY -= BalanceY * FMath::Clamp(Return, 0.0f, 1.0f);
	const float Magnitude = FMath::Sqrt(BalanceX * BalanceX + BalanceY * BalanceY);
	BalancePeak = FMath::Max(BalancePeak, Magnitude);
	if (Magnitude > 0.70f && !bStaggerLatched)
	{
		bStaggerLatched = true;
		++BalanceStaggerCount;
	}
	if (Magnitude <= 0.60f)
	{
		bStaggerLatched = false;
	}
	if (Magnitude > 1.0f)
	{
		BalanceOverLimitSeconds += DeltaSeconds;
		if (BalanceOverLimitSeconds >= 0.40f)
		{
			bBalanceFell = true;
			UE_LOG(LogTemp, Error, TEXT("ATreadTownTest: haul balance fall at %.1f m"), DistanceM);
		}
	}
	else
	{
		BalanceOverLimitSeconds = 0.0f;
	}

	if (GEngine)
	{
		const FColor Color = Magnitude >= 0.70f ? FColor::Red : (Magnitude >= 0.45f ? FColor::Yellow : FColor::Green);
		const TCHAR* Challenge = bOnBalanceSlope ? TEXT("重心考验") : TEXT("丢货风险");
		GEngine->AddOnScreenDebugMessage(9210, 0.0f, Color,
			FString::Printf(TEXT("%s  重心 %.0f%%  货物 %d/3  A/D 左右 · W/S 前后 · X 减载"),
				Challenge, Magnitude * 100.0f, CargoUnits));
	}
}

void ATreadTownTest::TickGiantStomp(float DeltaSeconds)
{
	ATreadBureauGiant* G = Giant();
	ATreadBuildingDestructionManager* DM = DestructionManager();
	if (!G || !DM) { Fail(TEXT("no giant or destruction manager for stomp")); return; }

	if (StageClock > MaxWalkTimeSec)
	{
		Rows.Add(FString::Printf(TEXT("stomp_collapsed=%d (timeout)"), StompCollapsed));
		if (StompCollapsed < 20)
			Fail(FString::Printf(TEXT("stomp: only %d buildings collapsed, need %d"),
				StompCollapsed, MinCollapseRequired));
		else
			Next();
		return;
	}

	if (!bStompRouteStarted)
	{
		// Hook OnFootfall: each step triggers trample at the foot position
		G->OnFootfall = [this, DM](const FVector& At)
		{
			const int32 Killed = DM->ApplyTrample(At, 30.0f, 1.0f, 90.0f);
			StompCollapsed += Killed;
		};

		// Walk the main street segment only
		TArray<FVector> Route;
		const float Z = G->GetActorLocation().Z;
		for (const FWaypoint& W : Waypoints)
		{
			if (W.Name == TEXT("town_approach") || W.Name == TEXT("town_enter") ||
				W.Name == TEXT("town_midpoint") || W.Name == TEXT("town_exit"))
				Route.Add(FVector(W.UE_X, W.UE_Y, Z));
		}
		if (Route.Num() == 0) { Fail(TEXT("no waypoints for stomp route")); return; }
		G->MoveAlong(Route, ETreadGiantGait::Walk);
		bStompRouteStarted = true;
	}

	const ETreadGiantPhase Phase = G->GetPhase();
	if (Phase != ETreadGiantPhase::Idle) bGiantWasMoving = true;

	if (bGiantWasMoving && Phase == ETreadGiantPhase::Idle)
	{
		G->OnFootfall = nullptr;
		Rows.Add(FString::Printf(TEXT("stomp_collapsed=%d"), StompCollapsed));
		if (StompCollapsed < 20)
			Fail(FString::Printf(TEXT("stomp: only %d buildings collapsed, need %d"),
				StompCollapsed, MinCollapseRequired));
		else
			Next();
	}
}

void ATreadTownTest::TickFPS(float DeltaSeconds)
{
	// Measure FPS for FpsMeasureSec seconds from mid-street viewpoint
	FpsFrames++;
	FpsAccum += DeltaSeconds;

	if (FpsAccum >= FpsMeasureSec)
	{
		const float AvgFPS = FpsFrames / FpsAccum;
		FpsMeasured = AvgFPS;
		const bool bEditorPIE = GetWorld() && GetWorld()->WorldType == EWorldType::PIE;
		Rows.Add(FString::Printf(TEXT("fps=%.1f frames=%d%s"), AvgFPS, FpsFrames,
			bEditorPIE ? TEXT(" (PIE editor throttled; standalone perf report is authoritative)") : TEXT("")));
		if (AvgFPS < 60.0f && !bEditorPIE)
			Fail(FString::Printf(TEXT("fps %.1f < 60 required"), AvgFPS));
		else
			Next();
	}
}

void ATreadTownTest::Shot(const FString& Name)
{
	if (!GetWorld()) return;
	ShotNames.AddUnique(Name);
	const FString ShotDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Screenshots"));
	IFileManager::Get().MakeDirectory(*ShotDir, true);
	const FString Path = FPaths::ConvertRelativePathToFull(
		FPaths::Combine(ShotDir, Name + TEXT(".png")));
	if (APlayerController* PC = UGameplayStatics::GetPlayerController(this, 0))
	{
		// PlayerController::ConsoleCommand routes HighResShot to the active game viewport.
		const FString Cmd = FString::Printf(TEXT("HighResShot 1920x1080 filename=%s"), *Path);
		PC->ConsoleCommand(Cmd, true);
		UE_LOG(LogTemp, Display, TEXT("ATreadTownTest HighResShot requested: %s"), *Path);
	}
	else
	{
		UE_LOG(LogTemp, Error, TEXT("ATreadTownTest could not request HighResShot %s: no player controller"), *Name);
	}
}

void ATreadTownTest::Fail(const FString& Why)
{
	Error = Why;
	UE_LOG(LogTemp, Error, TEXT("ATreadTownTest FAIL: %s"), *Why);
	Rows.Add(FString::Printf(TEXT("FAIL: %s"), *Why));
	Finish();
}

void ATreadTownTest::Finish()
{
	if (bFinished) return;
	bFinished = true;
	if (ATreadBureauGiant* G = Giant())
	{
		G->OnFootfall = nullptr;
	}

	const bool bOk = Error.IsEmpty();
	const bool bIsPIE = GetWorld() && GetWorld()->WorldType == EWorldType::PIE;
	const float AvgFPS = FpsMeasured > 0.0f ? FpsMeasured : (FrameSeconds > 0.0f ? Frames / FrameSeconds : 0.0f);
	const ATreadBureauGiant* ReportGiant = Giant();
	const float WalkStepHz = ReportGiant ? ReportGiant->GetWalkStepHz() : 0.0f;
	const float WalkRate = ReportGiant ? ReportGiant->GetRateFor(ETreadGiantGait::Walk) : 0.0f;
	const float RunRate = ReportGiant ? ReportGiant->GetRateFor(ETreadGiantGait::Run) : 0.0f;
	const float WalkSpeedMS = ReportGiant ? ReportGiant->GetLoopSpeedCmS(ETreadGiantGait::Walk) / 100.0f : 0.0f;
	const float RunSpeedMS = ReportGiant ? ReportGiant->GetLoopSpeedCmS(ETreadGiantGait::Run) / 100.0f : 0.0f;
	const float RouteLateralRmsCm = RouteLateralSamples > 0
		? FMath::Sqrt(static_cast<float>(RouteLateralSumSqCm2 / static_cast<double>(RouteLateralSamples)))
		: 0.0f;
	const float CorridorLateralRmsCm = CorridorLateralSamples > 0
		? FMath::Sqrt(static_cast<float>(CorridorLateralSumSqCm2 / static_cast<double>(CorridorLateralSamples)))
		: 0.0f;
	const float TownLateralRmsCm = TownLateralSamples > 0
		? FMath::Sqrt(static_cast<float>(TownLateralSumSqCm2 / static_cast<double>(TownLateralSamples)))
		: 0.0f;
	int32 CargoMeshesReady = 0;
	for (AStaticMeshActor* Cargo : CargoActors)
	{
		const UStaticMeshComponent* Mesh = Cargo ? Cargo->GetStaticMeshComponent() : nullptr;
		CargoMeshesReady += Mesh && CargoCube && Mesh->GetStaticMesh() == CargoCube ? 1 : 0;
	}
	FString TownBuildingRecordsJson = TEXT("[]");
	if (ATreadBuildingDestructionManager* DM = DestructionManager())
	{
		CollapsedTownNames = DM->GetTownCollapseNames();
		TownBuildingRecordsJson = DM->GetTownCollapseRecordsJson();
	}
	if (!ShotNames.Contains(TEXT("M6_Town_Exit"))) Shot(TEXT("M6_Town_Exit"));
	if (!ShotNames.Contains(TEXT("M6_Town_End"))) Shot(TEXT("M6_Town_End"));

	// Build JSON report
	FString RowsJson;
	for (const FString& R : Rows)
		RowsJson += FString::Printf(TEXT("  \"%s\",\n"), *JsonEscape(R));
	if (!RowsJson.IsEmpty())
		RowsJson.RemoveFromEnd(TEXT(",\n"));

	FString ShotJson;
	for (const FString& S : ShotNames)
	{
		ShotJson += FString::Printf(TEXT("    \"%s\",\n"), *JsonEscape(S));
	}
	if (!ShotJson.IsEmpty()) ShotJson.RemoveFromEnd(TEXT(",\n"));
	FString CollapseJson;
	for (const FString& S : CollapsedTownNames)
	{
		CollapseJson += FString::Printf(TEXT("    \"%s\",\n"), *JsonEscape(S));
	}
	if (!CollapseJson.IsEmpty()) CollapseJson.RemoveFromEnd(TEXT(",\n"));

	const FString Report = FString::Printf(
		TEXT("{\n  \"ok\": %s,\n  \"error\": \"%s\",\n  \"world_type\": \"%s\",\n  \"fps_measurement_valid\": %s,\n  \"avg_fps\": %.1f,\n  \"locomotion\": {\"walk_step_hz\": %.4f, \"walk_rate\": %.4f, \"run_rate\": %.4f, \"walk_speed_m_s\": %.2f, \"run_speed_m_s\": %.2f},\n  \"route_deviation\": {\"centerline\": \"UE_Y=0\", \"samples\": %d, \"max_abs_m\": %.4f, \"min_signed_m\": %.4f, \"max_signed_m\": %.4f, \"rms_m\": %.4f, \"finish_abs_m\": %.4f, \"outbound_corridor\": {\"starts_at_route_index\": 1, \"samples\": %d, \"max_abs_m\": %.4f, \"min_signed_m\": %.4f, \"max_signed_m\": %.4f, \"rms_m\": %.4f}, \"outbound_town_main_street\": {\"x_range_m\": [1000, 1800], \"samples\": %d, \"max_abs_m\": %.4f, \"min_signed_m\": %.4f, \"max_signed_m\": %.4f, \"rms_m\": %.4f}},\n  \"cargo_mesh_asset\": \"%s\",\n  \"cargo_mesh_ready\": %d,\n  \"stomp_collapsed\": %d,\n  \"collapsed_buildings\": [\n%s\n  ],\n  \"town_building_records\": %s,\n  \"screenshots\": [\n%s\n  ],\n  \"haul_challenge\": {\n    \"balance_peak\": %.3f,\n    \"stagger_count\": %d,\n    \"cargo_drops\": %d,\n    \"cargo_remaining\": %d,\n    \"balance_after_drop\": %.3f,\n    \"balance_fell\": %s,\n    \"auto_balance\": %s\n  },\n  \"namedChecks\": [\n%s\n  ]\n}"),
		bOk ? TEXT("true") : TEXT("false"),
		*JsonEscape(Error),
		bIsPIE ? TEXT("PIE") : TEXT("Game"),
		bIsPIE ? TEXT("false") : TEXT("true"),
		AvgFPS,
		WalkStepHz,
		WalkRate,
		RunRate,
		WalkSpeedMS,
		RunSpeedMS,
		RouteLateralSamples,
		RouteLateralMaxAbsCm / 100.0f,
		RouteLateralMinCm / 100.0f,
		RouteLateralMaxCm / 100.0f,
		RouteLateralRmsCm / 100.0f,
		RouteLateralEndAbsCm / 100.0f,
		CorridorLateralSamples,
		CorridorLateralMaxAbsCm / 100.0f,
		CorridorLateralMinCm / 100.0f,
		CorridorLateralMaxCm / 100.0f,
		CorridorLateralRmsCm / 100.0f,
		TownLateralSamples,
		TownLateralMaxAbsCm / 100.0f,
		TownLateralMinCm / 100.0f,
		TownLateralMaxCm / 100.0f,
		TownLateralRmsCm / 100.0f,
		*JsonEscape(CargoCube ? CargoCube->GetPathName() : TEXT("")),
		CargoMeshesReady,
		CollapsedTownNames.Num(),
		*CollapseJson,
		*TownBuildingRecordsJson,
		*ShotJson,
		BalancePeak,
		BalanceStaggerCount,
		CargoDrops,
		CargoUnits,
		BalanceAfterDrop,
		bBalanceFell ? TEXT("true") : TEXT("false"),
		bAutoBalance ? TEXT("true") : TEXT("false"),
		*RowsJson);

	const FString ReportPath = FPaths::ProjectSavedDir() / TEXT("M6Base/reports/M6_Town.json");
	FFileHelper::SaveStringToFile(Report, *ReportPath);
	UE_LOG(LogTemp, Display, TEXT("ATreadTownTest %s -> %s"), bOk ? TEXT("PASS") : TEXT("FAIL"), *ReportPath);

	FTimerHandle H;
	GetWorldTimerManager().SetTimer(H, [this]()
	{
		if (!GetWorld() || GetWorld()->WorldType != EWorldType::PIE)
		{
			FGenericPlatformMisc::RequestExit(false);
		}
	}, 2.0f, false);
}


