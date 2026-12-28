using UnrealBuildTool;
using System.Collections.Generic;

public class ExoWorldServerTarget : TargetRules
{
	public ExoWorldServerTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Server;
		DefaultBuildSettings = BuildSettingsVersion.V8;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_9;
		ExtraModuleNames.Add("ExoWorld");
	}
}
