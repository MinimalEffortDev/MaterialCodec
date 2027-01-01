using UnrealBuildTool;

public class MaterialCodec : ModuleRules
{
	public MaterialCodec(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new[]
		{
			"AssetRegistry", "ContentBrowser", "Core", "CoreUObject", "DesktopPlatform",
			"Engine", "GraphEditor", "Json", "MaterialEditor", "RenderCore", "RHI", "Slate", "SlateCore", "ToolMenus", "UnrealEd"
		});
	}
}
