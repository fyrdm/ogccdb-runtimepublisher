#include "OgcCdbTerrainModule.h"

#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "OgcCdbRuntimeApi.h"

#if PLATFORM_LINUX
#include <dlfcn.h>
#ifndef LM_ID_NEWLM
// glibc values; hidden when _GNU_SOURCE is not set
#define LM_ID_NEWLM -1
extern "C" void* dlmopen(long Lmid, const char* File, int Mode) noexcept;
#endif
#endif

#include <type_traits>

IMPLEMENT_MODULE(FOgcCdbTerrainModule, OgcCdbTerrain)

namespace
{
#if PLATFORM_WINDOWS
const TCHAR* const LibraryFile = TEXT("bin/ogccdb_runtime_c.dll");
#else
const TCHAR* const LibraryFile = TEXT("lib/libogccdb_runtime_c.so");
#endif
}

FOgcCdbTerrainModule& FOgcCdbTerrainModule::Get()
{
	return FModuleManager::LoadModuleChecked<FOgcCdbTerrainModule>(TEXT("OgcCdbTerrain"));
}

void FOgcCdbTerrainModule::ShutdownModule()
{
	// The library stays loaded until the process exits: worker threads of a
	// runtime that was not closed must not lose their code.
	Api.Reset();
}

const FOgcCdbRuntimeApi* FOgcCdbTerrainModule::GetRuntimeApi()
{
	if (bTriedLoad)
	{
		return Api.Get();
	}
	bTriedLoad = true;

	// OGCCDB_RUNTIME_LIBRARY overrides the copy inside the plugin.
	LibraryPath = FPlatformMisc::GetEnvironmentVariable(TEXT("OGCCDB_RUNTIME_LIBRARY"));
	if (LibraryPath.IsEmpty())
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("OgcCdbTerrain"));
		const FString BaseDir = Plugin.IsValid() ? Plugin->GetBaseDir() : FString();
		LibraryPath = FPaths::Combine(BaseDir, TEXT("Source/ThirdParty/OgcCdbRuntime"), LibraryFile);
	}
	LibraryPath = FPaths::ConvertRelativePathToFull(LibraryPath);

#if PLATFORM_LINUX
	// A link-map namespace of its own: the library and everything it pulls in
	// (the C and C++ standard libraries, GDAL, PROJ, ...) see only each other.
	// The engine executable exports its own C++ runtime (operator new/delete,
	// exception handling); in the default namespace the system C++ libraries
	// bind to parts of it and mix two allocators and two exception ABIs, with
	// or without RTLD_DEEPBIND. Only C types and runtime-owned memory cross
	// the C API, so the two namespaces never free each other's memory.
	LibraryHandle = dlmopen(LM_ID_NEWLM, TCHAR_TO_UTF8(*LibraryPath), RTLD_NOW | RTLD_LOCAL);
	if (!LibraryHandle)
	{
		const char* Error = dlerror();
		LoadError = FString::Printf(TEXT("Cannot load %s: %s"), *LibraryPath, Error ? UTF8_TO_TCHAR(Error) : TEXT("unknown error"));
		return nullptr;
	}
	auto Find = [this](const char* Name) { return dlsym(LibraryHandle, Name); };
#else
	// The GDAL DLLs and the DLLs they need are copied next to the library;
	// the folder stays on the DLL search path, since GDAL loads its format
	// plugins (and their DLLs) later, when a store is opened.
	FPlatformProcess::PushDllDirectory(*FPaths::GetPath(LibraryPath));
	LibraryHandle = FPlatformProcess::GetDllHandle(*LibraryPath);
	if (!LibraryHandle)
	{
		LoadError = FString::Printf(TEXT("Cannot load %s"), *LibraryPath);
		return nullptr;
	}
	auto Find = [this](const char* Name) { return FPlatformProcess::GetDllExport(LibraryHandle, UTF8_TO_TCHAR(Name)); };
#endif

	TUniquePtr<FOgcCdbRuntimeApi> Loaded = MakeUnique<FOgcCdbRuntimeApi>();
	FString Missing;
	auto Bind = [&](auto& Function, const char* Name)
	{
		Function = reinterpret_cast<std::remove_reference_t<decltype(Function)>>(Find(Name));
		if (!Function)
		{
			Missing += FString::Printf(TEXT(" %s"), UTF8_TO_TCHAR(Name));
		}
	};
	Bind(Loaded->DefaultOptions, "ogccdb_rt_default_options");
	Bind(Loaded->Open, "ogccdb_rt_open");
	Bind(Loaded->Close, "ogccdb_rt_close");
	Bind(Loaded->LastError, "ogccdb_rt_last_error");
	Bind(Loaded->Update, "ogccdb_rt_update");
	Bind(Loaded->GetTile, "ogccdb_rt_get_tile");
	Bind(Loaded->GetStats, "ogccdb_rt_get_stats");
	Bind(Loaded->Extent, "ogccdb_rt_extent");
	if (!Missing.IsEmpty())
	{
		LoadError = FString::Printf(TEXT("%s lacks:%s"), *LibraryPath, *Missing);
		return nullptr;
	}
	Loaded->SetOption = reinterpret_cast<decltype(Loaded->SetOption)>(Find("ogccdb_rt_set_option"));

	// GDAL format plugins (JPEG 2000 imagery) bundled next to the library.
	const FString PluginDir = FPaths::Combine(FPaths::GetPath(LibraryPath), TEXT("gdalplugins"));
	if (Loaded->SetOption && FPaths::DirectoryExists(PluginDir) &&
		FPlatformMisc::GetEnvironmentVariable(TEXT("GDAL_DRIVER_PATH")).IsEmpty())
	{
		Loaded->SetOption("GDAL_DRIVER_PATH", TCHAR_TO_UTF8(*PluginDir));
	}
	// PROJ's database and GDAL's data files bundled with the library (Windows):
	// they win over PROJ_LIB / GDAL_DATA in the environment, which other
	// installations set machine-wide and which point at files of other versions.
	const FString ShareDir = FPaths::Combine(FPaths::GetPath(LibraryPath), TEXT(".."), TEXT("share"));
	if (Loaded->SetOption && FPaths::FileExists(FPaths::Combine(ShareDir, TEXT("proj"), TEXT("proj.db"))))
	{
		Loaded->SetOption("PROJ_DATA", TCHAR_TO_UTF8(*FPaths::ConvertRelativePathToFull(FPaths::Combine(ShareDir, TEXT("proj")))));
	}
	if (Loaded->SetOption && FPaths::DirectoryExists(FPaths::Combine(ShareDir, TEXT("gdal"))))
	{
		Loaded->SetOption("GDAL_DATA", TCHAR_TO_UTF8(*FPaths::ConvertRelativePathToFull(FPaths::Combine(ShareDir, TEXT("gdal")))));
	}
	Api = MoveTemp(Loaded);
	return Api.Get();
}
