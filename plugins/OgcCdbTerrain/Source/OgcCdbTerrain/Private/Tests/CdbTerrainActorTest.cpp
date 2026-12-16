// Automation test: streams a real store through the actor, with no viewport.
// Run with the store folder in OGCCDB_TEST_CDB, for example:
//   UnrealEditor-Cmd <project>.uproject -ExecCmds="Automation RunTests OgcCdb; Quit" -unattended -nullrhi
#include "CdbTerrainActor.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCdbTerrainStreamsAStore, "OgcCdb.Terrain.StreamsAStore",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCdbTerrainStreamsAStore::RunTest(const FString& Parameters)
{
	const FString Cdb = FPlatformMisc::GetEnvironmentVariable(TEXT("OGCCDB_TEST_CDB"));
	if (Cdb.IsEmpty())
	{
		AddWarning(TEXT("Set OGCCDB_TEST_CDB to a CDB store folder to run this test."));
		return true;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& Context = GEngine->CreateNewWorldContext(EWorldType::Game);
	Context.SetCurrentWorld(World);
	ACdbTerrainActor* Terrain = World->SpawnActor<ACdbTerrainActor>();
	if (!TestNotNull(TEXT("actor spawned"), Terrain))
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
		return false;
	}
	Terrain->CdbPath.Path = Cdb;

	// 20 km above the origin (the store centre), looking straight down, north up.
	const FVector Eye(0.0, 0.0, 2.0e6);
	const FRotator Down(-90.0, -90.0, 0.0);
	const FIntPoint Viewport(1280, 720);
	bool bOpened = true;
	for (int32 Frame = 0; Frame < 600 && Terrain->GetShownTileCount() == 0; ++Frame)
	{
		bOpened = Terrain->UpdateForView(Eye, Down, 90.0f, Viewport);
		if (!bOpened)
		{
			break;
		}
		FPlatformProcess::Sleep(0.05f);
	}
	// A few more frames to refine and upload.
	for (int32 Frame = 0; bOpened && Frame < 100; ++Frame)
	{
		Terrain->UpdateForView(Eye, Down, 90.0f, Viewport);
		FPlatformProcess::Sleep(0.02f);
	}

	AddInfo(FString::Printf(TEXT("Status: %s"), *Terrain->Status));
	AddInfo(FString::Printf(TEXT("Tiles in engine: %d, shown: %d"), Terrain->GetTileCount(), Terrain->GetShownTileCount()));
	TestTrue(TEXT("store opened"), bOpened);
	TestTrue(TEXT("tiles shown"), Terrain->GetShownTileCount() > 0);

	FVector Centre;
	if (Terrain->GeodeticToWorld(Terrain->OriginLatitude, Terrain->OriginLongitude, Terrain->OriginHeight, Centre))
	{
		TestTrue(TEXT("origin at world zero"), Centre.Size() < 1.0);
	}

	Terrain->Destroy();
	GEngine->DestroyWorldContext(World);
	World->DestroyWorld(false);
	return true;
}

#endif  // WITH_DEV_AUTOMATION_TESTS
