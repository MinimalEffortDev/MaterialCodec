#include "MaterialCodec.h"
#include "MaterialCodecGraphCleanup.h"
#include "MaterialCodecUpdate.h"

#include "ContentBrowserMenuContexts.h"
#include "DesktopPlatformModule.h"
#include "Editor.h"
#include "EditorUndoClient.h"
#include "Framework/Application/SlateApplication.h"
#include "IContentBrowserSingleton.h"
#include "IDesktopPlatform.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionMaterialLayer.h"
#include "Materials/MaterialFunctionMaterialLayerBlend.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/FileHelper.h"
#include "Misc/ITransaction.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "ObjectTools.h"
#include "Modules/ModuleManager.h"
#include "Subsystems/AssetEditorSubsystem.h"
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
		if (!Material || !MaterialCodec::ExportForUpdate(*Material, Json, Error))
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

	bool OpenJsonFile(FString& OutPath, FString& OutJson)
	{
		IDesktopPlatform* Platform = FDesktopPlatformModule::Get();
		if (!Platform)
		{
			ShowError(TEXT("The platform file dialog is unavailable."));
			return false;
		}
		TArray<FString> Files;
		if (!Platform->OpenFileDialog(DialogParent(), TEXT("Open MaterialCodec JSON"), FPaths::ProjectSavedDir(),
			TEXT(""), JsonFilter, EFileDialogFlags::None, Files) || Files.IsEmpty())
		{
			return false;
		}
		const int64 Size = IFileManager::Get().FileSize(*Files[0]);
		if (Size < 0 || Size > MaterialCodec::MaxDocumentBytes || !FFileHelper::LoadFileToString(OutJson, *Files[0]))
		{
			ShowError(TEXT("Could not read the JSON file. The size limit is 16 MiB."));
			return false;
		}
		OutPath = MoveTemp(Files[0]);
		return true;
	}

	void ImportMaterial()
	{
		FString Json;
		FString Path;
		if (!OpenJsonFile(Path, Json))
		{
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
		Config.DefaultAssetName = ObjectTools::SanitizeObjectName(FPaths::GetBaseFilename(Path));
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

	void UpdateMaterial(const FAssetData Asset)
	{
		TStrongObjectPtr<UObject> Material(Asset.GetAsset());
		if (!Material || !Material->IsAsset())
		{
			ShowError(TEXT("The selected material asset could not be loaded."));
			return;
		}
		UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		if (Editors && Editors->FindEditorForAsset(Material.Get(), false))
		{
			ShowError(TEXT("Close the selected asset's editor before applying JSON."));
			return;
		}
		FString Json;
		FString Path;
		if (!OpenJsonFile(Path, Json))
		{
			return;
		}
		FString Error;
		MaterialCodec::FAssetChanges Changes;
		if (!MaterialCodec::UpdateAsset(*Material, Json, MaterialCodec::EUpdateMode::Preview, Changes, Error))
		{
			ShowError(Error);
			return;
		}
		if (Changes.IsEmpty())
		{
			FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("NoChanges", "The selected asset already matches the JSON."),
				LOCTEXT("UpdateTitle", "Apply MaterialCodec JSON"));
			return;
		}
		const FText Prompt = FText::Format(LOCTEXT("ConfirmUpdate", "Apply these changes to {0}?\n\n{1}"),
			FText::FromString(Material->GetPathName()), FText::FromString(Changes.ToString()));
		if (FMessageDialog::Open(EAppMsgType::YesNo, EAppReturnType::No, Prompt, LOCTEXT("UpdateTitle", "Apply MaterialCodec JSON"))
			!= EAppReturnType::Yes)
		{
			return;
		}
		if (!MaterialCodec::UpdateAsset(*Material, Json, MaterialCodec::EUpdateMode::ApplyWithUndo, Changes, Error))
		{
			ShowError(Error);
		}
	}

	class FMaterialCodecUndoClient final : public FSelfRegisteringEditorUndoClient
	{
	public:
		virtual bool MatchesContext(const FTransactionContext& Context,
			const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjects) const override
		{
			if (Context.Context != MaterialCodec::UpdateTransactionContext)
			{
				return false;
			}
			UpdatedAsset = Context.PrimaryObject;
			return UpdatedAsset.IsValid();
		}

		virtual void PostUndo(bool bSuccess) override
		{
			if (bSuccess)
			{
				if (UObject* Asset = UpdatedAsset.Get())
				{
					MaterialCodec::RefreshUpdatedAsset(*Asset);
				}
			}
			UpdatedAsset.Reset();
		}

		virtual void PostRedo(bool bSuccess) override
		{
			PostUndo(bSuccess);
		}

	private:
		mutable TWeakObjectPtr<UObject> UpdatedAsset;
	};

	void RegisterAssetMenu(UClass* TargetClass)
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
					if (Context->bCanBeModified)
					{
						Section.AddMenuEntry(TEXT("MaterialCodec.Update"), LOCTEXT("Update", "Apply MaterialCodec JSON…"),
							LOCTEXT("UpdateTip", "Preview and apply JSON exported from this asset."), FSlateIcon(),
							FUIAction(FExecuteAction::CreateStatic(&UpdateMaterial, Asset)));
					}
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
		UndoClient.Reset();
		UToolMenus::UnRegisterStartupCallback(StartupHandle);
		UToolMenus::UnregisterOwner(this);
	}

private:
	void RegisterMenus()
	{
		const FToolMenuOwnerScoped Owner(this);
		MaterialCodec::GraphCleanup::RegisterMenus();
		RegisterAssetMenu(UMaterialInterface::StaticClass());
		RegisterAssetMenu(UMaterialFunction::StaticClass());
		if (GEditor)
		{
			UndoClient = MakeUnique<FMaterialCodecUndoClient>();
		}

		UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
		ToolsMenu->FindOrAddSection(TEXT("MaterialCodec")).AddMenuEntry(TEXT("MaterialCodec.Import"),
			LOCTEXT("Import", "Import Material from JSON…"),
			LOCTEXT("ImportTip", "Create a material asset from a MaterialCodec JSON file."), FSlateIcon(),
			FUIAction(FExecuteAction::CreateStatic(&ImportMaterial)));
	}

	FDelegateHandle StartupHandle;
	TUniquePtr<FMaterialCodecUndoClient> UndoClient;
};

IMPLEMENT_MODULE(FMaterialCodecModule, MaterialCodec)

#undef LOCTEXT_NAMESPACE
