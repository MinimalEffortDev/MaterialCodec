#include "MaterialCodec.h"
#include "MaterialCodecGraphCleanup.h"

#include "ContentBrowserMenuContexts.h"
#include "DesktopPlatformModule.h"
#include "Framework/Application/SlateApplication.h"
#include "IContentBrowserSingleton.h"
#include "IDesktopPlatform.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionMaterialLayer.h"
#include "Materials/MaterialFunctionMaterialLayerBlend.h"
#include "Materials/MaterialInstanceConstant.h"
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
		UObject* Material = Asset.GetAsset();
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
		TStrongObjectPtr<UObject> Decoded(MaterialCodec::Decode(Json, Error));
		if (!Decoded)
		{
			ShowError(Error);
			return;
		}

		FSaveAssetDialogConfig Config;
		Config.DialogTitleOverride = LOCTEXT("Destination", "Create Material from JSON");
		Config.DefaultPath = TEXT("/Game");
		Config.DefaultAssetName = ObjectTools::SanitizeObjectName(FPaths::GetBaseFilename(Files[0]));
		const FString Prefix = Decoded->IsA<UMaterialFunction>() ? TEXT("MF_")
			: Decoded->IsA<UMaterialInstanceConstant>() ? TEXT("MI_") : TEXT("M_");
		if (!Config.DefaultAssetName.StartsWith(Prefix))
		{
			Config.DefaultAssetName = Prefix + Config.DefaultAssetName;
		}
		Config.AssetClassNames.Add(Decoded->GetClass()->GetClassPathName());
		const FString ObjectPath = IContentBrowserSingleton::Get().CreateModalSaveAssetDialog(Config);
		if (ObjectPath.IsEmpty())
		{
			return;
		}

		UObject* Material = MaterialCodec::CreateAsset(*Decoded, ObjectPath, Error);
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

	void RegisterExportMenu(UClass* TargetClass)
	{
		UToolMenu* AssetMenu = UE::ContentBrowser::ExtendToolMenu_AssetContextMenu(TargetClass);
		AssetMenu->FindOrAddSection(TEXT("MaterialCodec")).AddDynamicEntry(TEXT("MaterialCodec.ExportEntry"),
			FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& Section)
			{
				const UContentBrowserAssetContextMenuContext* Context = Section.FindContext<UContentBrowserAssetContextMenuContext>();
				if (!Context || Context->SelectedAssets.Num() != 1)
				{
					return;
				}
				const FAssetData& Asset = Context->SelectedAssets[0];
				if (Asset.AssetClassPath == UMaterial::StaticClass()->GetClassPathName()
					|| Asset.AssetClassPath == UMaterialInstanceConstant::StaticClass()->GetClassPathName()
					|| Asset.AssetClassPath == UMaterialFunction::StaticClass()->GetClassPathName()
					|| Asset.AssetClassPath == UMaterialFunctionMaterialLayer::StaticClass()->GetClassPathName()
					|| Asset.AssetClassPath == UMaterialFunctionMaterialLayerBlend::StaticClass()->GetClassPathName())
				{
					Section.AddMenuEntry(TEXT("MaterialCodec.Export"), LOCTEXT("Export", "Export Material to JSON"),
						LOCTEXT("ExportTip", "Save this material asset as editable MaterialCodec JSON."), FSlateIcon(),
						FUIAction(FExecuteAction::CreateStatic(&ExportMaterial, Asset)));
				}
			}));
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
		MaterialCodec::GraphCleanup::RegisterMenus();
		RegisterExportMenu(UMaterialInterface::StaticClass());
		RegisterExportMenu(UMaterialFunction::StaticClass());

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
