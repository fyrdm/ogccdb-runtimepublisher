#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"

#include "CdbTerrainActor.generated.h"

class UMaterialInterface;
class UProceduralMeshComponent;
struct FCdbTerrainState;

/**
 * Streams the terrain of an OGC CDB 1.3 store (Elevation + Imagery) around the
 * camera, in the editor viewport and in play. Tile choice, loading and meshing
 * happen in ogccdb-runtimepublisher; this actor only uploads and shows tiles.
 *
 * World frame: a local east-north-up frame at the origin (store centre by
 * default), X east, Y south, Z up, in centimetres, attached to this actor.
 * The earth's curvature is kept, so far tiles bend down below Z = 0.
 */
UCLASS(ClassGroup = (Terrain), meta = (DisplayName = "CDB Terrain"))
class OGCCDBTERRAIN_API ACdbTerrainActor : public AActor
{
	GENERATED_BODY()

public:
	ACdbTerrainActor();

	/** Root folder of the CDB store: the folder that holds Metadata and Tiles. */
	UPROPERTY(EditAnywhere, Category = "CDB")
	FDirectoryPath CdbPath;

	/** Put the origin at the centre of the store's extent (at Origin Height). */
	UPROPERTY(EditAnywhere, Category = "CDB|Origin")
	bool bOriginAtStoreCentre = true;

	/** Latitude of the origin, degrees (WGS-84). */
	UPROPERTY(EditAnywhere, Category = "CDB|Origin", meta = (EditCondition = "!bOriginAtStoreCentre", ClampMin = "-90", ClampMax = "90"))
	double OriginLatitude = 0.0;

	/** Longitude of the origin, degrees (WGS-84). */
	UPROPERTY(EditAnywhere, Category = "CDB|Origin", meta = (EditCondition = "!bOriginAtStoreCentre", ClampMin = "-180", ClampMax = "180"))
	double OriginLongitude = 0.0;

	/** Height of the origin in metres, in the store's height reference (CDB 1.3 stores heights above the ellipsoid; a store built with geoid heights uses those). This height is at Z = 0. */
	UPROPERTY(EditAnywhere, Category = "CDB|Origin")
	double OriginHeight = 0.0;

	/** Refine a tile while one data texel covers more than this many pixels. Lower: sharper, more tiles. */
	UPROPERTY(EditAnywhere, Category = "CDB|Quality", meta = (ClampMin = "0.25", ClampMax = "16"))
	float MaxScreenError = 1.5f;

	/** Grid cells per tile side. */
	UPROPERTY(EditAnywhere, Category = "CDB|Quality", meta = (ClampMin = "2", ClampMax = "256"))
	int32 MeshResolution = 32;

	/** LODs to refine past the finest data in the store (smoother close-up relief). */
	UPROPERTY(EditAnywhere, Category = "CDB|Quality", meta = (ClampMin = "0", ClampMax = "8"))
	int32 ExtraLods = 3;

	/** New tiles uploaded per frame (0: all). Fewer: smoother frame rate, slower refinement. */
	UPROPERTY(EditAnywhere, Category = "CDB|Performance", meta = (ClampMin = "0"))
	int32 MaxUploadsPerFrame = 8;

	/** Tiles kept hidden for reuse before they are destroyed. */
	UPROPERTY(EditAnywhere, Category = "CDB|Performance", meta = (ClampMin = "0"))
	int32 MaxHiddenTiles = 128;

	/** Memory for built tiles inside the runtime, MB. */
	UPROPERTY(EditAnywhere, Category = "CDB|Performance", meta = (ClampMin = "64"))
	int32 TileBudgetMB = 768;

	/** Build collision for the tiles, so characters can walk on them and traces hit them. Costs time per tile. */
	UPROPERTY(EditAnywhere, Category = "CDB|Collision")
	bool bCollision = false;

	/**
	 * Material of the tiles. It needs a texture parameter named Texture Parameter
	 * Name for the imagery. Empty: in the editor a simple material is made on the
	 * fly; a packaged game needs one set here.
	 */
	UPROPERTY(EditAnywhere, Category = "CDB|Look")
	TObjectPtr<UMaterialInterface> TileMaterial;

	UPROPERTY(EditAnywhere, Category = "CDB|Look")
	FName TextureParameterName = TEXT("Imagery");

	/** Reverses the triangle order. Off: the runtime's counter-clockwise (seen from
	 *  above, east-north-up) triangles become clockwise in the engine's mirrored
	 *  frame (Y south), which the engine draws as front faces. Turn on if the terrain
	 *  shows only from below. */
	UPROPERTY(EditAnywhere, Category = "CDB|Look", AdvancedDisplay)
	bool bReverseWinding = false;

	/** Stream tiles for the editor viewport camera when not playing. */
	UPROPERTY(EditAnywhere, Category = "CDB")
	bool bUpdateInEditor = true;

	/** What the actor is doing: tiles drawn, loading, errors. */
	UPROPERTY(VisibleAnywhere, Transient, Category = "CDB")
	FString Status;

	/** Closes the store and opens it again with the current settings. */
	UFUNCTION(CallInEditor, BlueprintCallable, Category = "CDB")
	void Reload();

	/** Moves the editor viewport camera above the origin, looking at the terrain. */
	UFUNCTION(CallInEditor, Category = "CDB")
	void MoveEditorCameraToOrigin();

	/** World position of a WGS-84 point (degrees, metres). False until the store is open. */
	UFUNCTION(BlueprintCallable, Category = "CDB")
	bool GeodeticToWorld(double Latitude, double Longitude, double Height, FVector& WorldLocation) const;

	/** WGS-84 point (degrees, metres) of a world position. False until the store is open. */
	UFUNCTION(BlueprintCallable, Category = "CDB")
	bool WorldToGeodetic(const FVector& WorldLocation, double& Latitude, double& Longitude, double& Height) const;

	/**
	 * Streams for a camera given in world space (horizontal field of view in
	 * degrees, viewport in pixels): opens the store if needed, uploads new tiles
	 * and shows or hides tiles. Tick() calls it with the editor or player camera.
	 * Returns false if the store is not open or the update failed (see Status).
	 */
	bool UpdateForView(const FVector& Location, const FRotator& Rotation, float FovXDegrees, FIntPoint ViewportSize);

	/** Tile components in the engine, shown or hidden. */
	int32 GetTileCount() const { return TileMeshes.Num(); }
	/** Tile components on screen. */
	int32 GetShownTileCount() const;

	virtual void Tick(float DeltaSeconds) override;
	virtual bool ShouldTickIfViewportsOnly() const override { return true; }
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	virtual void Destroyed() override;
	virtual void BeginDestroy() override;
#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
#endif

private:
	bool OpenStore();
	void CloseStore();
	void DestroyTiles();
	bool GetViewCamera(FVector& Location, FRotator& Rotation, float& FovXDegrees, FIntPoint& ViewportSize) const;
	UMaterialInterface* GetTileMaterial();

	UPROPERTY(VisibleAnywhere, Category = "CDB")
	TObjectPtr<USceneComponent> Root;

	/** Tile components, kept here so the garbage collector sees them. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UProceduralMeshComponent>> TileMeshes;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> GeneratedMaterial;

	/** Native state (runtime handle, frame, tile map); freed in CloseStore(). */
	FCdbTerrainState* State = nullptr;
	bool bOpenFailed = false;
};
