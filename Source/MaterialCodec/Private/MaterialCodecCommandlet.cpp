#include "MaterialCodecCommandlet.h"

#include "MaterialCodec.h"
#include "HAL/FileManager.h"
#include "Materials/MaterialInterface.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"

DEFINE_LOG_CATEGORY_STATIC(LogMaterialCodecCommandlet, Log, All);

UMaterialCodecCommandlet::UMaterialCodecCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

int32 UMaterialCodecCommandlet::Main(const FString& Params)
{
	if (FParse::Param(*Params, TEXT("Help")))
	{
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("-run=MaterialCodec -Mode=Export|Validate|Import -Json=<file> [-Asset=/Game/Path/Name.Name]"));
		return 0;
	}

	FString Mode;
	FString JsonPath;
	FString AssetPath;
	FParse::Value(*Params, TEXT("Mode="), Mode);
	FParse::Value(*Params, TEXT("Json="), JsonPath);
	FParse::Value(*Params, TEXT("Asset="), AssetPath);
	const bool bExport = Mode.Equals(TEXT("Export"), ESearchCase::IgnoreCase);
	const bool bImport = Mode.Equals(TEXT("Import"), ESearchCase::IgnoreCase);
	const bool bValidate = Mode.Equals(TEXT("Validate"), ESearchCase::IgnoreCase);
	if ((!bExport && !bImport && !bValidate) || JsonPath.IsEmpty()
		|| ((bExport || bImport) && !FPackageName::IsValidObjectPath(AssetPath)))
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Use -Mode=Export|Validate|Import -Json=<file> and an Unreal object path in -Asset for export/import."));
		return 1;
	}
	JsonPath = FPaths::ConvertRelativePathToFull(JsonPath);

	FString Json;
	FString Error;
	if (bExport)
	{
		UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, *AssetPath);
		if (!Material)
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not load Material '%s'."), *AssetPath);
			return 1;
		}
		if (!MaterialCodec::Export(*Material, Json, Error))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
			return 1;
		}
		if (!FFileHelper::SaveStringToFile(Json, *JsonPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
			&IFileManager::Get(), FILEWRITE_NoReplaceExisting))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not create JSON file '%s'."), *JsonPath);
			return 1;
		}
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Exported '%s' to '%s'."), *AssetPath, *JsonPath);
		return 0;
	}

	const int64 Bytes = IFileManager::Get().FileSize(*JsonPath);
	if (Bytes < 0 || Bytes > MaterialCodec::MaxDocumentBytes || !FFileHelper::LoadFileToString(Json, *JsonPath))
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not read JSON file '%s' within the 16 MiB size limit."), *JsonPath);
		return 1;
	}
	TStrongObjectPtr<UMaterialInterface> Decoded(MaterialCodec::Decode(Json, Error));
	if (!Decoded)
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
		return 1;
	}
	if (bValidate)
	{
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Validated '%s'."), *JsonPath);
		return 0;
	}

	FString PackageFile;
	if (!FPackageName::TryConvertLongPackageNameToFilename(FPackageName::ObjectPathToPackageName(AssetPath),
		PackageFile, FPackageName::GetAssetPackageExtension()))
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not resolve a package filename for '%s'."), *AssetPath);
		return 1;
	}
	UMaterialInterface* Material = MaterialCodec::CreateAsset(*Decoded, AssetPath, Error);
	if (!Material || !Error.IsEmpty())
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
		return 1;
	}
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	if (!UPackage::SavePackage(Material->GetPackage(), Material, *PackageFile, SaveArgs))
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not save '%s'."), *PackageFile);
		return 1;
	}
	UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Imported '%s' to '%s'."), *JsonPath, *AssetPath);
	return 0;
}
