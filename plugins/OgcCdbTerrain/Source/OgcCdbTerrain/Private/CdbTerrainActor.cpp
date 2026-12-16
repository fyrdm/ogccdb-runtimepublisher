#include "CdbTerrainActor.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/SceneComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/Paths.h"
#include "ProceduralMeshComponent.h"
#include "TextureResource.h"

#include "OgcCdbGeoFrame.h"
#include "OgcCdbRuntimeApi.h"
#include "OgcCdbTerrainModule.h"
#include "OgcCdbTileResidency.h"

#if WITH_EDITOR
#include "Editor.h"
#include "LevelEditorViewport.h"
#include "MaterialEditingLibrary.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#endif

#include <cmath>
#include <unordered_map>
#include <vector>

DEFINE_LOG_CATEGORY_STATIC(LogCdbTerrain, Log, All);

struct FCdbTerrainState
{
	const FOgcCdbRuntimeApi* Api = nullptr;
	ogccdb_rt_terrain* Runtime = nullptr;
	OgcCdb::GeoFrame Frame;
	OgcCdb::TileResidency Residency;
	std::unordered_map<OgcCdb::TileKey, UProceduralMeshComponent*, OgcCdb::TileKeyHash> Meshes;
	double NextStatusTime = 0.0;
};

namespace
{
constexpr double RadiansPerDegree = 3.14159265358979323846 / 180.0;

FVector ToFVector(const double V[3])
{
	return FVector(V[0], V[1], V[2]);
}

#if WITH_EDITOR
FLevelEditorViewportClient* FindLevelViewport()
{
	if (GCurrentLevelEditingViewportClient && GCurrentLevelEditingViewportClient->IsPerspective())
	{
		return GCurrentLevelEditingViewportClient;
	}
	if (GEditor)
	{
		for (FLevelEditorViewportClient* Client : GEditor->GetLevelViewportClients())
		{
			if (Client && Client->IsPerspective())
			{
				return Client;
			}
		}
	}
	return nullptr;
}
#endif

// One render tile as a mesh component under `Parent`, hidden until shown.
UProceduralMeshComponent* CreateTileMesh(AActor* Owner, USceneComponent* Parent, const OgcCdb::GeoFrame& Frame,
	const ogccdb_rt_tile& Tile, UMaterialInterface* Material, FName TextureParameter, bool bCollision, bool bReverseWinding)
{
	UProceduralMeshComponent* Mesh = NewObject<UProceduralMeshComponent>(Owner, NAME_None, RF_Transient);
	Mesh->SetMobility(EComponentMobility::Movable);
	Mesh->bUseAsyncCooking = true;
	Mesh->SetupAttachment(Parent);
	Mesh->SetVisibility(false);
	Mesh->RegisterComponent();

	// The tile centre is placed in double precision; vertices are float offsets from it.
	double Center[3];
	Frame.PositionToEngine(Tile.center, Center);
	Mesh->SetRelativeLocation(ToFVector(Center));

	TArray<FVector> Vertices;
	TArray<FVector> Normals;
	TArray<FVector2D> UVs;
	Vertices.SetNumUninitialized(Tile.vertex_count);
	Normals.SetNumUninitialized(Tile.vertex_count);
	UVs.SetNumUninitialized(Tile.vertex_count);
	for (int32 i = 0; i < Tile.vertex_count; ++i)
	{
		const double P[3] = {Tile.positions[3 * i], Tile.positions[3 * i + 1], Tile.positions[3 * i + 2]};
		const double N[3] = {Tile.normals[3 * i], Tile.normals[3 * i + 1], Tile.normals[3 * i + 2]};
		double Out[3];
		Frame.OffsetToEngine(P, Out);
		Vertices[i] = ToFVector(Out);
		Frame.DirectionToEngine(N, Out);
		Normals[i] = ToFVector(Out);
		UVs[i] = FVector2D(Tile.uvs[2 * i], Tile.uvs[2 * i + 1]);
	}
	TArray<int32> Triangles;
	Triangles.SetNumUninitialized(Tile.index_count);
	for (int32 i = 0; i + 2 < Tile.index_count; i += 3)
	{
		Triangles[i] = static_cast<int32>(Tile.indices[i]);
		Triangles[i + 1] = static_cast<int32>(Tile.indices[bReverseWinding ? i + 2 : i + 1]);
		Triangles[i + 2] = static_cast<int32>(Tile.indices[bReverseWinding ? i + 1 : i + 2]);
	}
	Mesh->CreateMeshSection(0, Vertices, Triangles, Normals, UVs, TArray<FColor>(), TArray<FProcMeshTangent>(), bCollision);

	if (Tile.image_rgb && Tile.image_width > 0 && Tile.image_height > 0)
	{
		UTexture2D* Texture = UTexture2D::CreateTransient(Tile.image_width, Tile.image_height, PF_B8G8R8A8);
		if (Texture)
		{
			Texture->SRGB = true;
			Texture->AddressX = TA_Clamp;
			Texture->AddressY = TA_Clamp;
			FTexture2DMipMap& Mip = Texture->GetPlatformData()->Mips[0];
			uint8* Dst = static_cast<uint8*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
			const int64 Pixels = static_cast<int64>(Tile.image_width) * Tile.image_height;
			for (int64 p = 0; p < Pixels; ++p)
			{
				Dst[4 * p + 0] = Tile.image_rgb[3 * p + 2];
				Dst[4 * p + 1] = Tile.image_rgb[3 * p + 1];
				Dst[4 * p + 2] = Tile.image_rgb[3 * p + 0];
				Dst[4 * p + 3] = 255;
			}
			Mip.BulkData.Unlock();
			Texture->UpdateResource();

			UMaterialInstanceDynamic* Instance = UMaterialInstanceDynamic::Create(Material, Mesh);
			Instance->SetTextureParameterValue(TextureParameter, Texture);
			Mesh->SetMaterial(0, Instance);
			return Mesh;
		}
	}
	Mesh->SetMaterial(0, Material);
	return Mesh;
}
}  // namespace

ACdbTerrainActor::ACdbTerrainActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;
}

bool ACdbTerrainActor::OpenStore()
{
	if (State)
	{
		return true;
	}
	if (bOpenFailed)
	{
		return false;
	}
	auto Fail = [this](const FString& Message)
	{
		Status = Message;
		bOpenFailed = true;
		UE_LOG(LogCdbTerrain, Warning, TEXT("%s"), *Message);
		return false;
	};
	if (CdbPath.Path.IsEmpty())
	{
		return Fail(TEXT("Set CDB Path to the store's root folder (the one with Metadata and Tiles)."));
	}

	FOgcCdbTerrainModule& Module = FOgcCdbTerrainModule::Get();
	const FOgcCdbRuntimeApi* Api = Module.GetRuntimeApi();
	if (!Api)
	{
		return Fail(Module.GetLoadError());
	}

	ogccdb_rt_options Options;
	Api->DefaultOptions(&Options);
	Options.mesh_resolution = MeshResolution;
	Options.max_screen_error = MaxScreenError;
	Options.extra_lods = ExtraLods;
	Options.tile_budget_bytes = static_cast<uint64_t>(TileBudgetMB) << 20;

	const FString Path = FPaths::ConvertRelativePathToFull(CdbPath.Path);
	ogccdb_rt_terrain* Runtime = Api->Open(TCHAR_TO_UTF8(*Path), &Options);
	if (!Runtime)
	{
		return Fail(FString::Printf(TEXT("Cannot open %s: %s"), *Path, UTF8_TO_TCHAR(Api->LastError())));
	}

	if (bOriginAtStoreCentre)
	{
		double South = 0, West = 0, North = 0, East = 0;
		if (Api->Extent(Runtime, &South, &West, &North, &East) == 0)
		{
			OriginLatitude = 0.5 * (South + North);
			OriginLongitude = 0.5 * (West + East);
		}
	}

	State = new FCdbTerrainState();
	State->Api = Api;
	State->Runtime = Runtime;
	State->Frame = OgcCdb::GeoFrame::At(OriginLatitude, OriginLongitude, OriginHeight);
	State->Residency = OgcCdb::TileResidency(static_cast<std::size_t>(FMath::Max(0, MaxHiddenTiles)));
	Status = FString::Printf(TEXT("Opened %s, origin %.5f, %.5f, %.1f m"), *Path, OriginLatitude, OriginLongitude, OriginHeight);
	UE_LOG(LogCdbTerrain, Log, TEXT("%s"), *Status);
	return true;
}

void ACdbTerrainActor::CloseStore()
{
	if (!State)
	{
		return;
	}
	if (State->Runtime)
	{
		State->Api->Close(State->Runtime);  // waits for its worker threads
	}
	delete State;
	State = nullptr;
}

void ACdbTerrainActor::DestroyTiles()
{
	for (UProceduralMeshComponent* Mesh : TileMeshes)
	{
		if (IsValid(Mesh))
		{
			Mesh->DestroyComponent();
		}
	}
	TileMeshes.Empty();
	if (State)
	{
		State->Meshes.clear();
		State->Residency.Clear();
	}
}

void ACdbTerrainActor::Reload()
{
	DestroyTiles();
	CloseStore();
	bOpenFailed = false;
	Status = TEXT("Reloading");
}

UMaterialInterface* ACdbTerrainActor::GetTileMaterial()
{
	if (TileMaterial)
	{
		return TileMaterial;
	}
	if (GeneratedMaterial)
	{
		return GeneratedMaterial;
	}
#if WITH_EDITOR
	// Imagery as base colour, matte. Made in memory, not saved with the level.
	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	auto* Sample = Cast<UMaterialExpressionTextureSampleParameter2D>(UMaterialEditingLibrary::CreateMaterialExpression(
		Material, UMaterialExpressionTextureSampleParameter2D::StaticClass(), -400, 0));
	Sample->ParameterName = TextureParameterName;
	Sample->Texture = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture"));
	UMaterialEditingLibrary::ConnectMaterialProperty(Sample, TEXT("RGB"), MP_BaseColor);
	auto* Roughness = Cast<UMaterialExpressionConstant>(
		UMaterialEditingLibrary::CreateMaterialExpression(Material, UMaterialExpressionConstant::StaticClass(), -400, 300));
	Roughness->R = 1.0f;
	UMaterialEditingLibrary::ConnectMaterialProperty(Roughness, TEXT(""), MP_Roughness);
	// Compile asynchronously. UMaterialEditingLibrary::RecompileMaterial would also
	// build texture streaming data, which compiles debug view shaders in a modal
	// dialog on the game thread and can block the editor for minutes on a fresh
	// shader cache; a transient material with run-time textures needs none.
	Material->PreEditChange(nullptr);
	Material->PostEditChange();
	GeneratedMaterial = Material;
#else
	UE_LOG(LogCdbTerrain, Warning, TEXT("No Tile Material set; tiles use the default material."));
	GeneratedMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
#endif
	return GeneratedMaterial;
}

bool ACdbTerrainActor::GetViewCamera(FVector& Location, FRotator& Rotation, float& FovXDegrees, FIntPoint& ViewportSize) const
{
	UWorld* World = GetWorld();
#if WITH_EDITOR
	if (World->WorldType == EWorldType::Editor)
	{
		FLevelEditorViewportClient* Client = FindLevelViewport();
		if (!Client || !Client->Viewport)
		{
			return false;
		}
		Location = Client->GetViewLocation();
		Rotation = Client->GetViewRotation();
		FovXDegrees = Client->ViewFOV;
		ViewportSize = Client->Viewport->GetSizeXY();
		return true;
	}
#endif
	APlayerCameraManager* Manager = UGameplayStatics::GetPlayerCameraManager(World, 0);
	UGameViewportClient* GameViewport = World->GetGameViewport();
	if (!Manager || !GameViewport || !GameViewport->Viewport)
	{
		return false;
	}
	Location = Manager->GetCameraLocation();
	Rotation = Manager->GetCameraRotation();
	FovXDegrees = Manager->GetFOVAngle();
	ViewportSize = GameViewport->Viewport->GetSizeXY();
	return true;
}

void ACdbTerrainActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const bool bEditorWorld = World->WorldType == EWorldType::Editor;
	if (!bEditorWorld && !World->IsGameWorld())
	{
		return;  // asset previews and the like
	}
#if WITH_EDITOR
	if (bEditorWorld && (!bUpdateInEditor || (GEditor && GEditor->PlayWorld)))
	{
		return;  // while playing, the play world's copy of this actor streams
	}
#endif

	FVector Location;
	FRotator Rotation;
	float FovX = 90.0f;
	FIntPoint Size(0, 0);
	if (GetViewCamera(Location, Rotation, FovX, Size))
	{
		UpdateForView(Location, Rotation, FovX, Size);
	}
}

bool ACdbTerrainActor::UpdateForView(const FVector& Location, const FRotator& Rotation, float FovXDegrees, FIntPoint ViewportSize)
{
	if (ViewportSize.X <= 0 || ViewportSize.Y <= 0 || !OpenStore())
	{
		return false;
	}

	// Camera in this actor's frame, then in ECEF.
	const FTransform& ToWorld = GetActorTransform();
	const FRotationMatrix Axes(Rotation);
	const FVector LocalPosition = ToWorld.InverseTransformPosition(Location);
	const FVector LocalForward = ToWorld.InverseTransformVectorNoScale(Axes.GetUnitAxis(EAxis::X));
	const FVector LocalUp = ToWorld.InverseTransformVectorNoScale(Axes.GetUnitAxis(EAxis::Z));
	const double P[3] = {LocalPosition.X, LocalPosition.Y, LocalPosition.Z};
	const double F[3] = {LocalForward.X, LocalForward.Y, LocalForward.Z};
	const double U[3] = {LocalUp.X, LocalUp.Y, LocalUp.Z};

	ogccdb_rt_camera Camera = {};
	State->Frame.PositionToEcef(P, Camera.position);
	State->Frame.DirectionToEcef(F, Camera.direction);
	State->Frame.DirectionToEcef(U, Camera.up);
	Camera.aspect = static_cast<double>(ViewportSize.X) / ViewportSize.Y;
	// The engine's field of view is horizontal; the runtime wants the vertical one.
	Camera.fov_y = 2.0 * std::atan(std::tan(0.5 * FovXDegrees * RadiansPerDegree) / Camera.aspect);
	Camera.viewport_height = ViewportSize.Y;
	Camera.near_plane = 1.0;
	Camera.far_plane = 2.0e7;

	const FOgcCdbRuntimeApi& Api = *State->Api;
	const int32 Count = Api.Update(State->Runtime, &Camera);
	if (Count < 0)
	{
		Status = FString::Printf(TEXT("Update failed: %s"), UTF8_TO_TCHAR(Api.LastError()));
		return false;
	}

	std::vector<ogccdb_rt_tile> Tiles(static_cast<std::size_t>(Count));
	std::vector<OgcCdb::TileKey> Keys(static_cast<std::size_t>(Count));
	for (int32 i = 0; i < Count; ++i)
	{
		ogccdb_rt_tile& Tile = Tiles[static_cast<std::size_t>(i)];
		Api.GetTile(State->Runtime, i, &Tile);
		Keys[static_cast<std::size_t>(i)] = {Tile.geocell_lat, Tile.geocell_lon, Tile.lod, Tile.u, Tile.r};
	}

	UMaterialInterface* Material = GetTileMaterial();
	for (const std::size_t Index : State->Residency.Missing(Keys, MaxUploadsPerFrame))
	{
		UProceduralMeshComponent* Mesh = CreateTileMesh(
			this, Root, State->Frame, Tiles[Index], Material, TextureParameterName, bCollision, bReverseWinding);
		TileMeshes.Add(Mesh);
		State->Meshes[Keys[Index]] = Mesh;
		State->Residency.Add(Keys[Index]);
	}

	const OgcCdb::TileResidency::Changes Changes = State->Residency.Apply(Keys);
	auto Find = [this](const OgcCdb::TileKey& Key) -> UProceduralMeshComponent*
	{
		const auto It = State->Meshes.find(Key);
		return It != State->Meshes.end() ? It->second : nullptr;
	};
	for (const OgcCdb::TileKey& Key : Changes.Show)
	{
		if (UProceduralMeshComponent* Mesh = Find(Key))
		{
			Mesh->SetVisibility(true);
		}
	}
	for (const OgcCdb::TileKey& Key : Changes.Hide)
	{
		if (UProceduralMeshComponent* Mesh = Find(Key))
		{
			Mesh->SetVisibility(false);
		}
	}
	for (const OgcCdb::TileKey& Key : Changes.Evict)
	{
		if (UProceduralMeshComponent* Mesh = Find(Key))
		{
			TileMeshes.RemoveSingleSwap(Mesh);
			if (IsValid(Mesh))
			{
				Mesh->DestroyComponent();
			}
		}
		State->Meshes.erase(Key);
	}

	const double Now = FPlatformTime::Seconds();
	if (Now >= State->NextStatusTime)
	{
		State->NextStatusTime = Now + 0.5;
		ogccdb_rt_stats Stats = {};
		Api.GetStats(State->Runtime, &Stats);
		Status = FString::Printf(TEXT("Drawn %d (%s), loading %llu, queued %llu, in engine %d, failed %llu"), Count,
			Changes.Switched ? TEXT("shown") : TEXT("uploading"), static_cast<unsigned long long>(Stats.loading),
			static_cast<unsigned long long>(Stats.queued), TileMeshes.Num(),
			static_cast<unsigned long long>(Stats.failed_total));
		const UWorld* World = GetWorld();
		if (World && World->IsGameWorld() && GEngine)
		{
			GEngine->AddOnScreenDebugMessage(static_cast<uint64>(GetUniqueID()), 0.6f, FColor::White, Status);
		}
	}
	return true;
}

int32 ACdbTerrainActor::GetShownTileCount() const
{
	int32 Shown = 0;
	for (const UProceduralMeshComponent* Mesh : TileMeshes)
	{
		if (IsValid(Mesh) && Mesh->IsVisible())
		{
			++Shown;
		}
	}
	return Shown;
}

bool ACdbTerrainActor::GeodeticToWorld(double Latitude, double Longitude, double Height, FVector& WorldLocation) const
{
	if (!State)
	{
		return false;
	}
	double Ecef[3], Local[3];
	OgcCdb::GeoFrame::GeodeticToEcef(Latitude, Longitude, Height, Ecef);
	State->Frame.PositionToEngine(Ecef, Local);
	WorldLocation = GetActorTransform().TransformPosition(ToFVector(Local));
	return true;
}

bool ACdbTerrainActor::WorldToGeodetic(const FVector& WorldLocation, double& Latitude, double& Longitude, double& Height) const
{
	if (!State)
	{
		return false;
	}
	const FVector Local = GetActorTransform().InverseTransformPosition(WorldLocation);
	const double P[3] = {Local.X, Local.Y, Local.Z};
	double Ecef[3];
	State->Frame.PositionToEcef(P, Ecef);
	OgcCdb::GeoFrame::EcefToGeodetic(Ecef, Latitude, Longitude, Height);
	return true;
}

void ACdbTerrainActor::MoveEditorCameraToOrigin()
{
#if WITH_EDITOR
	if (FLevelEditorViewportClient* Client = FindLevelViewport())
	{
		// 3 km south of the origin and 5 km above it, looking north and down.
		Client->SetViewLocation(GetActorTransform().TransformPosition(FVector(0.0, 300000.0, 500000.0)));
		Client->SetViewRotation(FRotator(-55.0, -90.0, 0.0));
		Client->Invalidate();
	}
#endif
}

void ACdbTerrainActor::EndPlay(const EEndPlayReason::Type Reason)
{
	DestroyTiles();
	CloseStore();
	Super::EndPlay(Reason);
}

void ACdbTerrainActor::Destroyed()
{
	DestroyTiles();
	CloseStore();
	Super::Destroyed();
}

void ACdbTerrainActor::BeginDestroy()
{
	CloseStore();
	Super::BeginDestroy();
}

#if WITH_EDITOR
void ACdbTerrainActor::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	Super::PostEditChangeProperty(Event);
	const FProperty* Property = Event.MemberProperty;
	if (!Property || Property->GetOwnerClass() != ACdbTerrainActor::StaticClass() ||
		Event.ChangeType == EPropertyChangeType::Interactive)
	{
		return;  // transform edits and slider drags do not reload
	}
	const FName Name = Property->GetFName();
	if (Name == GET_MEMBER_NAME_CHECKED(ACdbTerrainActor, Status) ||
		Name == GET_MEMBER_NAME_CHECKED(ACdbTerrainActor, bUpdateInEditor))
	{
		return;
	}
	if (Name == GET_MEMBER_NAME_CHECKED(ACdbTerrainActor, TextureParameterName))
	{
		GeneratedMaterial = nullptr;
	}
	Reload();
}
#endif
