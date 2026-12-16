#include "CdbFlyPawn.h"

#include "Components/InputComponent.h"
#include "Engine/Engine.h"
#include "GameFramework/FloatingPawnMovement.h"
#include "InputCoreTypes.h"

ACdbFlyPawn::ACdbFlyPawn()
{
	// Large terrain: no collision sphere bumping into tiles, no gravity.
	SetActorEnableCollision(false);
}

void ACdbFlyPawn::BeginPlay()
{
	Super::BeginPlay();
	ApplySpeed(true);
}

void ACdbFlyPawn::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);
	PlayerInputComponent->BindKey(EKeys::MouseScrollUp, IE_Pressed, this, &ACdbFlyPawn::Faster);
	PlayerInputComponent->BindKey(EKeys::MouseScrollDown, IE_Pressed, this, &ACdbFlyPawn::Slower);
	PlayerInputComponent->BindKey(EKeys::LeftShift, IE_Pressed, this, &ACdbFlyPawn::BoostOn);
	PlayerInputComponent->BindKey(EKeys::LeftShift, IE_Released, this, &ACdbFlyPawn::BoostOff);
}

void ACdbFlyPawn::Faster()
{
	SpeedMetresPerSecond = FMath::Min(SpeedMetresPerSecond * WheelFactor, MaxSpeedMetresPerSecond);
	ApplySpeed(true);
}

void ACdbFlyPawn::Slower()
{
	SpeedMetresPerSecond = FMath::Max(SpeedMetresPerSecond / WheelFactor, MinSpeedMetresPerSecond);
	ApplySpeed(true);
}

void ACdbFlyPawn::BoostOn()
{
	bBoost = true;
	ApplySpeed(false);
}

void ACdbFlyPawn::BoostOff()
{
	bBoost = false;
	ApplySpeed(false);
}

void ACdbFlyPawn::ApplySpeed(bool bShow)
{
	UFloatingPawnMovement* Movement = Cast<UFloatingPawnMovement>(GetMovementComponent());
	if (!Movement)
	{
		return;
	}
	const float CentimetresPerSecond = SpeedMetresPerSecond * 100.0f * (bBoost ? BoostFactor : 1.0f);
	Movement->MaxSpeed = CentimetresPerSecond;
	// Reach full speed in about a quarter of a second and stop as quickly.
	Movement->Acceleration = CentimetresPerSecond * 4.0f;
	Movement->Deceleration = CentimetresPerSecond * 8.0f;
	if (bShow && GEngine)
	{
		GEngine->AddOnScreenDebugMessage(static_cast<uint64>(GetUniqueID()), 1.5f, FColor::Yellow,
			FString::Printf(TEXT("Speed %.0f m/s (mouse wheel; Shift x%.0f)"), SpeedMetresPerSecond, BoostFactor));
	}
}

ACdbFlyGameMode::ACdbFlyGameMode()
{
	DefaultPawnClass = ACdbFlyPawn::StaticClass();
}
