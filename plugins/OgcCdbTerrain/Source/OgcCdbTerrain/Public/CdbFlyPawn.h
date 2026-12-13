#pragma once

#include "CoreMinimal.h"
#include "GameFramework/DefaultPawn.h"
#include "GameFramework/GameModeBase.h"

#include "CdbFlyPawn.generated.h"

/**
 * A free-flying camera for kilometre-scale terrain, with the default pawn's
 * keys (W A S D, E and Q up and down, mouse to look). The mouse wheel changes
 * the speed, Shift flies 5 times faster while held, and the speed shows on
 * screen when it changes.
 */
UCLASS(meta = (DisplayName = "CDB Fly Pawn"))
class OGCCDBTERRAIN_API ACdbFlyPawn : public ADefaultPawn
{
	GENERATED_BODY()

public:
	ACdbFlyPawn();

	/** Speed at start, metres per second. */
	UPROPERTY(EditAnywhere, Category = "CDB Flight", meta = (ClampMin = "1"))
	float SpeedMetresPerSecond = 100.0f;

	UPROPERTY(EditAnywhere, Category = "CDB Flight", meta = (ClampMin = "0.1"))
	float MinSpeedMetresPerSecond = 5.0f;

	UPROPERTY(EditAnywhere, Category = "CDB Flight", meta = (ClampMin = "1"))
	float MaxSpeedMetresPerSecond = 5000.0f;

	/** Factor per mouse-wheel step. */
	UPROPERTY(EditAnywhere, Category = "CDB Flight", meta = (ClampMin = "1.05"))
	float WheelFactor = 1.5f;

	/** Factor while Shift is held. */
	UPROPERTY(EditAnywhere, Category = "CDB Flight", meta = (ClampMin = "1"))
	float BoostFactor = 5.0f;

	virtual void BeginPlay() override;
	virtual void SetupPlayerInputComponent(UInputComponent* PlayerInputComponent) override;

private:
	void Faster();
	void Slower();
	void BoostOn();
	void BoostOff();
	void ApplySpeed(bool bShow);

	bool bBoost = false;
};

/** Game mode whose player flies with ACdbFlyPawn. */
UCLASS(meta = (DisplayName = "CDB Fly Game Mode"))
class OGCCDBTERRAIN_API ACdbFlyGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ACdbFlyGameMode();
};
