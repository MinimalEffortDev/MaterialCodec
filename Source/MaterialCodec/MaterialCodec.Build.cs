using UnrealBuildTool;

public class MaterialCodec : ModuleRules
{
	public MaterialCodec(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new[]
		{
			"AssetRegistry", "ContentBrowser", "Core", "CoreUObject", "DesktopPlatform",
			"Engine", "Json", "MaterialEditor", "Slate", "SlateCore", "ToolMenus", "UnrealEd"
		});
	}
}
