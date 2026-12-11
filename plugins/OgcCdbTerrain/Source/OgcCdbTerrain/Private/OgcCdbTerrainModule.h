#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "Templates/UniquePtr.h"

struct FOgcCdbRuntimeApi;

class FOgcCdbTerrainModule : public IModuleInterface
{
public:
	static FOgcCdbTerrainModule& Get();

	virtual void ShutdownModule() override;

	/** The runtime's C functions, loaded on first use; nullptr if the library
	 *  could not be loaded (see GetLoadError()). Game thread only. */
	const FOgcCdbRuntimeApi* GetRuntimeApi();
	const FString& GetLoadError() const { return LoadError; }
	/** Path of the shared library that was (or would be) loaded. */
	const FString& GetLibraryPath() const { return LibraryPath; }

private:
	void* LibraryHandle = nullptr;
	TUniquePtr<FOgcCdbRuntimeApi> Api;
	FString LoadError;
	FString LibraryPath;
	bool bTriedLoad = false;
};
