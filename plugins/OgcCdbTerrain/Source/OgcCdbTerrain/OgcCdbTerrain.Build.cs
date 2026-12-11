// Build rules of the plugin module. The runtime is not linked: the module loads
// the shared library ogccdb_runtime_c at run time (see OgcCdbTerrainModule.cpp),
// so only its C header is needed here. scripts/stage-engine-plugin.sh puts the
// header and the library in Source/ThirdParty/OgcCdbRuntime.
using System.IO;
using UnrealBuildTool;

public class OgcCdbTerrain : ModuleRules
{
	public OgcCdbTerrain(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "ProceduralMeshComponent" });
		PrivateDependencyModuleNames.AddRange(new string[] { "Projects", "RenderCore", "RHI" });
		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(new string[] { "UnrealEd", "MaterialEditor" });
		}

		string RuntimeDir = Path.GetFullPath(Path.Combine(ModuleDirectory, "..", "ThirdParty", "OgcCdbRuntime"));
		PrivateIncludePaths.Add(Path.Combine(RuntimeDir, "include"));

		// Ship the library with packaged builds (same path, relative to the plugin).
		string Library = Target.Platform == UnrealTargetPlatform.Win64
			? Path.Combine(RuntimeDir, "bin", "ogccdb_runtime_c.dll")
			: Path.Combine(RuntimeDir, "lib", "libogccdb_runtime_c.so");
		if (File.Exists(Library))
		{
			RuntimeDependencies.Add(Library);
		}
	}
}
