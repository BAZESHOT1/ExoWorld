using UnrealBuildTool;

public class ExoWorld : ModuleRules
{
	public ExoWorld(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"ProceduralMeshComponent",
			"Json",
			"JsonUtilities",
			"Slate",
			"SlateCore",
			"RenderCore",
			"RHI",
			"PhysicsCore"
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"ApplicationCore"
		});

		PublicIncludePaths.AddRange(new string[]
		{
			"ExoWorld"
		});
	}
}
