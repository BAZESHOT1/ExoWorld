using UnrealBuildTool;
using System.Collections.Generic;

public class ExoWorldEditorTarget : TargetRules
{
	public ExoWorldEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.V8;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_9;
		ExtraModuleNames.Add("ExoWorld");
	}
}
