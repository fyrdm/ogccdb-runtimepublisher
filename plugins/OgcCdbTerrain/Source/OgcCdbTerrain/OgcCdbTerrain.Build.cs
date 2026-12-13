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
		PrivateDependencyModuleNames.AddRange(new string[] { "Projects", "RenderCore", "RHI", "InputCore" });
		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(new string[] { "UnrealEd", "MaterialEditor" });
		}

		string RuntimeDir = Path.GetFullPath(Path.Combine(ModuleDirectory, "..", "ThirdParty", "OgcCdbRuntime"));
		PrivateIncludePaths.Add(Path.Combine(RuntimeDir, "include"));

		// Ship the library with packaged builds (same paths, relative to the plugin).
		// On Windows its folder also holds the DLLs it needs and GDAL's plugins,
		// and share holds PROJ's database and GDAL's data files.
		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			string BinDir = Path.Combine(RuntimeDir, "bin");
			if (Directory.Exists(BinDir))
			{
				foreach (string DllFile in Directory.GetFiles(BinDir, "*.dll", SearchOption.AllDirectories))
				{
					RuntimeDependencies.Add(DllFile);
				}
			}
			string ShareDir = Path.Combine(RuntimeDir, "share");
			if (Directory.Exists(ShareDir))
			{
				foreach (string DataFile in Directory.GetFiles(ShareDir, "*", SearchOption.AllDirectories))
				{
					RuntimeDependencies.Add(DataFile);
				}
			}
		}
		else
		{
			string Library = Path.Combine(RuntimeDir, "lib", "libogccdb_runtime_c.so");
			if (File.Exists(Library))
			{
				RuntimeDependencies.Add(Library);
			}
		}
	}
}
