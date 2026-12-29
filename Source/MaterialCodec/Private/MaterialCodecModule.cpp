#include "MaterialCodec.h"

#include "ContentBrowserMenuContexts.h"
#include "DesktopPlatformModule.h"
#include "Framework/Application/SlateApplication.h"
#include "IContentBrowserSingleton.h"
#include "IDesktopPlatform.h"
#include "Materials/Material.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "ObjectTools.h"
#include "Modules/ModuleManager.h"
#include "ToolMenus.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "MaterialCodec"

namespace
{
	void ShowError(const FString& Message)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Message), LOCTEXT("ErrorTitle", "MaterialCodec"));
	}

	const void* DialogParent()
	{
		return FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr);
	}

	constexpr TCHAR JsonFilter[] = TEXT("JSON files (*.json)|*.json");

	void ExportMaterial(const FAssetData Asset)
	{
		UMaterial* Material = Cast<UMaterial>(Asset.GetAsset());
		FString Json;
		FString Error;
		if (!Material || !MaterialCodec::Export(*Material, Json, Error))
		{
			ShowError(Material ? Error : TEXT("The selected material could not be loaded."));
			return;
		}
		IDesktopPlatform* Platform = FDesktopPlatformModule::Get();
		if (!Platform)
		{
			ShowError(TEXT("The platform file dialog is unavailable."));
			return;
		}
		TArray<FString> Files;
		if (!Platform->SaveFileDialog(DialogParent(), TEXT("Export MaterialCodec JSON"), FPaths::ProjectSavedDir(),
			Material->GetName() + TEXT(".json"), JsonFilter, EFileDialogFlags::None, Files) || Files.IsEmpty())
		{
			return;
		}
		if (!FFileHelper::SaveStringToFile(Json, *Files[0], FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			ShowError(FString::Printf(TEXT("Could not write '%s'."), *Files[0]));
		}
	}

	void ImportMaterial()
	{
		IDesktopPlatform* Platform = FDesktopPlatformModule::Get();
		if (!Platform)
		{
			ShowError(TEXT("The platform file dialog is unavailable."));
			return;
		}
		TArray<FString> Files;
		if (!Platform->OpenFileDialog(DialogParent(), TEXT("Open MaterialCodec JSON"), FPaths::ProjectSavedDir(),
			TEXT(""), JsonFilter, EFileDialogFlags::None, Files) || Files.IsEmpty())
		{
			return;
		}
		const int64 Size = IFileManager::Get().FileSize(*Files[0]);
		FString Json;
		if (Size < 0 || Size > MaterialCodec::MaxDocumentBytes || !FFileHelper::LoadFileToString(Json, *Files[0]))
		{
			ShowError(TEXT("Could not read the JSON file. The size limit is 16 MiB."));
			return;
		}
		FString Error;
		TStrongObjectPtr<UMaterial> Decoded(MaterialCodec::Decode(Json, Error));
		if (!Decoded)
		{
			ShowError(Error);
			return;
		}

		FSaveAssetDialogConfig Config;
		Config.DialogTitleOverride = LOCTEXT("Destination", "Create Material from JSON");
		Config.DefaultPath = TEXT("/Game");
		Config.DefaultAssetName = ObjectTools::SanitizeObjectName(FPaths::GetBaseFilename(Files[0]));
		if (!Config.DefaultAssetName.StartsWith(TEXT("M_")))
		{
			Config.DefaultAssetName = TEXT("M_") + Config.DefaultAssetName;
		}
		Config.AssetClassNames.Add(UMaterial::StaticClass()->GetClassPathName());
		const FString ObjectPath = IContentBrowserSingleton::Get().CreateModalSaveAssetDialog(Config);
		if (ObjectPath.IsEmpty())
		{
			return;
		}

		UMaterial* Material = MaterialCodec::CreateAsset(*Decoded, ObjectPath, Error);
		if (!Material)
		{
			ShowError(Error);
			return;
		}
		IContentBrowserSingleton::Get().SyncBrowserToAssets(TArray<UObject*>{ Material });
		if (!Error.IsEmpty())
		{
			ShowError(TEXT("The material was created with shader compile errors. Review it before saving.\n\n") + Error);
		}
	}
}

class FMaterialCodecModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		StartupHandle = UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FMaterialCodecModule::RegisterMenus));
	}

	virtual void ShutdownModule() override
	{
		UToolMenus::UnRegisterStartupCallback(StartupHandle);
		UToolMenus::UnregisterOwner(this);
	}

private:
	void RegisterMenus()
	{
		const FToolMenuOwnerScoped Owner(this);
		UToolMenu* AssetMenu = UE::ContentBrowser::ExtendToolMenu_AssetContextMenu(UMaterial::StaticClass());
		AssetMenu->FindOrAddSection(TEXT("MaterialCodec")).AddDynamicEntry(TEXT("MaterialCodec.ExportEntry"),
			FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& Section)
			{
				const UContentBrowserAssetContextMenuContext* Context = Section.FindContext<UContentBrowserAssetContextMenuContext>();
				if (!Context)
				{
					return;
				}
				const TArray<FAssetData> Materials = Context->GetSelectedAssetsOfType(UMaterial::StaticClass());
				if (Materials.Num() == 1 && Context->SelectedAssets.Num() == 1)
				{
					Section.AddMenuEntry(TEXT("MaterialCodec.Export"), LOCTEXT("Export", "Export Material to JSON"),
						LOCTEXT("ExportTip", "Save this material graph as editable MaterialCodec JSON."), FSlateIcon(),
						FUIAction(FExecuteAction::CreateStatic(&ExportMaterial, Materials[0])));
				}
			}));

		UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
		ToolsMenu->FindOrAddSection(TEXT("MaterialCodec")).AddMenuEntry(TEXT("MaterialCodec.Import"),
			LOCTEXT("Import", "Import Material from JSON…"),
			LOCTEXT("ImportTip", "Create a material asset from a MaterialCodec JSON file."), FSlateIcon(),
			FUIAction(FExecuteAction::CreateStatic(&ImportMaterial)));
	}

	FDelegateHandle StartupHandle;
};

IMPLEMENT_MODULE(FMaterialCodecModule, MaterialCodec)

#undef LOCTEXT_NAMESPACE
