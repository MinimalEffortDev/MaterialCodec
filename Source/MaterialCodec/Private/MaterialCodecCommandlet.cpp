#include "MaterialCodecCommandlet.h"

#include "MaterialCodec.h"
#include "MaterialCodecGraphCleanup.h"
#include "MaterialCodecUpdate.h"
#include "HAL/FileManager.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode.h"
#include "MaterialGraph/MaterialGraphNode_Root.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInterface.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"

DEFINE_LOG_CATEGORY_STATIC(LogMaterialCodecCommandlet, Log, All);

namespace
{
	bool LoadJson(const FString& JsonPath, FString& OutJson)
	{
		const int64 Bytes = IFileManager::Get().FileSize(*JsonPath);
		if (Bytes < 0 || Bytes > MaterialCodec::MaxDocumentBytes || !FFileHelper::LoadFileToString(OutJson, *JsonPath))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not read JSON file '%s' within the 16 MiB size limit."), *JsonPath);
			return false;
		}
		return true;
	}

	UObject* LoadJsonMaterial(const FString& JsonPath)
	{
		FString Json;
		if (!LoadJson(JsonPath, Json))
		{
			return nullptr;
		}
		FString Error;
		UObject* Decoded = MaterialCodec::Decode(Json, Error);
		if (!Decoded)
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
		}
		return Decoded;
	}

	bool SaveJsonMaterial(UObject& Material, const FString& JsonPath, bool bCheckRoundTrip = false)
	{
		FString Json;
		FString Error;
		if (!MaterialCodec::Export(Material, Json, Error))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
			return false;
		}
		if (bCheckRoundTrip)
		{
			TStrongObjectPtr<UObject> Decoded(MaterialCodec::Decode(Json, Error));
			FString Reexported;
			const FString Name = Material.GetName();
			if (!Decoded || !MaterialCodec::Export(*Decoded, Reexported, Error, &Name) || Reexported != Json)
			{
				UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Round trip failed for '%s': %s"), *Material.GetPathName(),
					Error.IsEmpty() ? TEXT("Re-export changed the JSON.") : *Error);
				return false;
			}
		}
		if (Material.IsAsset() && !MaterialCodec::ExportForUpdate(Material, Json, Error))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
			return false;
		}
		if (!FFileHelper::SaveStringToFile(Json, *JsonPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
			&IFileManager::Get(), FILEWRITE_NoReplaceExisting))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not create JSON file '%s'."), *JsonPath);
			return false;
		}
		return true;
	}

	bool SaveExistingMaterial(UObject& Material)
	{
		FString PackageFile;
		if (!FPackageName::DoesPackageExist(Material.GetPackage()->GetName(), &PackageFile))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("No existing package for '%s'."), *Material.GetPathName());
			return false;
		}
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		if (!UPackage::SavePackage(Material.GetPackage(), &Material, *PackageFile, SaveArgs))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not save '%s'."), *PackageFile);
			return false;
		}
		return true;
	}

	bool UpdateExistingMaterial(const FString& AssetPath, const FString& JsonPath, MaterialCodec::EUpdateMode Mode)
	{
		UObject* Asset = LoadObject<UObject>(nullptr, *AssetPath);
		FString PackageFile;
		if (!Asset || !Asset->IsAsset() || !AssetPath.Equals(Asset->GetPathName(), ESearchCase::IgnoreCase)
			|| !FPackageName::DoesPackageExist(Asset->GetPackage()->GetName(), &PackageFile))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("In-place import requires an existing saved asset at '%s'."), *AssetPath);
			return false;
		}
		if (Mode == MaterialCodec::EUpdateMode::Apply && IFileManager::Get().IsReadOnly(*PackageFile))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("The existing package is read-only: '%s'."), *PackageFile);
			return false;
		}
		FString Json;
		if (!LoadJson(JsonPath, Json))
		{
			return false;
		}
		FString Error;
		MaterialCodec::FAssetChanges Changes;
		if (!MaterialCodec::UpdateAsset(*Asset, Json, Mode, Changes, Error))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
			return false;
		}
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("%s\n%s"), *AssetPath, *Changes.ToString());
		return Mode == MaterialCodec::EUpdateMode::Preview || Changes.IsEmpty() || SaveExistingMaterial(*Asset);
	}

	bool SaveNewMaterial(UObject& Source, const FString& ObjectPath)
	{
		FString PackageFile;
		if (!FPackageName::TryConvertLongPackageNameToFilename(FPackageName::ObjectPathToPackageName(ObjectPath),
			PackageFile, FPackageName::GetAssetPackageExtension()))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not resolve a package filename for '%s'."), *ObjectPath);
			return false;
		}
		FString Error;
		UObject* Material = MaterialCodec::CreateAsset(Source, ObjectPath, Error);
		if (!Material || !Error.IsEmpty())
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("%s"), *Error);
			return false;
		}
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		if (!UPackage::SavePackage(Material->GetPackage(), Material, *PackageFile, SaveArgs))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not save '%s'."), *PackageFile);
			return false;
		}
		return true;
	}

	struct FCleanupScope
	{
		FGuid SubgraphId;
		TSet<FGuid> Nodes;
		bool bRoot = false;
		bool bOutputSelected = false;

		bool HasNodeSelection() const { return bOutputSelected || !Nodes.IsEmpty(); }
	};

	bool ParseCleanupScope(const FString& Params, FCleanupScope& Scope)
	{
		FString Graph;
		if (FParse::Value(*Params, TEXT("-Graph="), Graph))
		{
			Scope.bRoot = Graph.Equals(TEXT("Root"), ESearchCase::IgnoreCase);
			if (!Scope.bRoot && (!FGuid::Parse(Graph, Scope.SubgraphId) || !Scope.SubgraphId.IsValid()))
			{
				UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("-Graph requires Root or a Composite node GUID."));
				return false;
			}
		}
		FString Nodes;
		if (FParse::Value(*Params, TEXT("-Nodes="), Nodes, false))
		{
			TArray<FString> Ids;
			Nodes.ParseIntoArray(Ids, TEXT(","), false);
			for (FString& Id : Ids)
			{
				Id.TrimStartAndEndInline();
				if (Id.Equals(TEXT("Output"), ESearchCase::IgnoreCase))
				{
					Scope.bOutputSelected = true;
					continue;
				}
				FGuid Guid;
				if (!FGuid::Parse(Id, Guid) || !Guid.IsValid())
				{
					UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Invalid node ID '%s' in -Nodes."), *Id);
					return false;
				}
				Scope.Nodes.Add(Guid);
			}
			if (!Scope.HasNodeSelection())
			{
				UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("-Nodes requires at least one node GUID or Output."));
				return false;
			}
		}
		return true;
	}

	bool CleanMaterial(UMaterial& Working, UMaterialFunction* Function, const FCleanupScope& Scope,
		bool bArrange, bool bReroute, int32& Moved, int32& Rerouted)
	{
		UMaterialGraph* Root = &MaterialCodec::GraphCleanup::RebuildGraph(Working, Function);

		TArray<UMaterialGraph*> Graphs = MaterialCodec::GraphCleanup::GetMaterialGraphs(*Root);
		Graphs.RemoveAll([Root, &Scope](const UMaterialGraph* Graph)
		{
			if (Scope.bRoot)
			{
				return Graph != Root;
			}
			return Scope.SubgraphId.IsValid() && (!Graph->SubgraphExpression
				|| Graph->SubgraphExpression->GetMaterialExpressionId() != Scope.SubgraphId);
		});
		if (Graphs.IsEmpty())
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("No subgraph matches -Graph in the source material."));
			return false;
		}

		TSet<FGuid> Found;
		TMap<UMaterialGraph*, TSet<UEdGraphNode*>> Selections;
		bool bFoundOutput = false;
		if (Scope.HasNodeSelection())
		{
			for (UMaterialGraph* Graph : Graphs)
			{
				if (Graph == Root && Scope.bOutputSelected && Graph->RootNode)
				{
					Selections.FindOrAdd(Graph).Add(Graph->RootNode);
					bFoundOutput = true;
				}
				for (UEdGraphNode* Node : Graph->Nodes)
				{
					const UMaterialGraphNode* MaterialNode = Cast<UMaterialGraphNode>(Node);
					if (MaterialNode && MaterialNode->MaterialExpression)
					{
						const FGuid Id = MaterialNode->MaterialExpression->GetMaterialExpressionId();
						if (Scope.Nodes.Contains(Id))
						{
							if (Found.Contains(Id))
							{
								UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Node GUID '%s' is ambiguous."), *Id.ToString());
								return false;
							}
							Found.Add(Id);
							Selections.FindOrAdd(Graph).Add(Node);
						}
					}
				}
			}
			if (Found.Num() != Scope.Nodes.Num() || (Scope.bOutputSelected && !bFoundOutput))
			{
				UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("At least one -Nodes entry is not in the requested graph scope."));
				return false;
			}
		}

		const TSet<UEdGraphNode*> AllNodes;
		for (UMaterialGraph* Graph : Graphs)
		{
			const TSet<UEdGraphNode*>* Selection = Scope.HasNodeSelection() ? Selections.Find(Graph) : &AllNodes;
			if (!Selection)
			{
				continue;
			}
			if (bArrange)
			{
				Moved += MaterialCodec::GraphCleanup::Arrange(*Graph, *Selection);
			}
			if (bReroute)
			{
				Rerouted += MaterialCodec::GraphCleanup::RerouteLongWires(*Graph, *Selection);
			}
		}
		if (Function)
		{
			Function->GetExpressionCollection() = Working.GetExpressionCollection();
			for (UMaterialExpression* Expression : Function->GetExpressions())
			{
				Expression->Material = nullptr;
				Expression->Function = Function;
			}
		}
		return true;
	}

	bool ReadAssetList(const FString& ListPath, TArray<FString>& Paths)
	{
		if (!FFileHelper::LoadFileToStringArray(Paths, *FPaths::ConvertRelativePathToFull(ListPath)))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not read asset list '%s'."), *ListPath);
			return false;
		}
		TSet<FName> UniquePaths;
		for (FString& Path : Paths)
		{
			Path.TrimStartAndEndInline();
			if (Path.IsEmpty())
			{
				continue;
			}
			if (!FPackageName::IsValidObjectPath(Path) || UniquePaths.Contains(FName(*Path)))
			{
				UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Invalid or duplicate object path '%s' in asset list."), *Path);
				return false;
			}
			UniquePaths.Add(FName(*Path));
		}
		Paths.RemoveAll([](const FString& Path) { return Path.IsEmpty(); });
		if (Paths.IsEmpty())
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("The asset list is empty."));
			return false;
		}
		return true;
	}

	bool CleanExistingMaterial(const FString& Path, const FCleanupScope& Scope, bool bArrange, bool bReroute)
	{
		UMaterial* Material = LoadObject<UMaterial>(nullptr, *Path);
		if (!Material || !Material->IsAsset() || !Path.Equals(Material->GetPathName(), ESearchCase::IgnoreCase))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("In-place cleanup requires an existing base Material at '%s'."), *Path);
			return false;
		}
		int32 Moved = 0;
		int32 Rerouted = 0;
		if (!CleanMaterial(*Material, nullptr, Scope, bArrange, bReroute, Moved, Rerouted)
			|| ((Moved > 0 || Rerouted > 0) && !SaveExistingMaterial(*Material)))
		{
			return false;
		}
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Processed '%s'. Moved %d nodes and rerouted %d wires."),
			*Path, Moved, Rerouted);
		return true;
	}

	bool RunGraphCleanup(const FString& Params, const FString& AssetPath, const FString& JsonPath, bool bArrange, bool bReroute)
	{
		FString OutputAsset;
		FString OutputJson;
		FParse::Value(*Params, TEXT("-OutputAsset="), OutputAsset);
		FParse::Value(*Params, TEXT("-OutputJson="), OutputJson);
		FString AssetList;
		const bool bHasAssetList = FParse::Value(*Params, TEXT("-AssetList="), AssetList);
		if (FParse::Param(*Params, TEXT("InPlace")))
		{
			const bool bHasAsset = !AssetPath.IsEmpty();
			if (bHasAsset == bHasAssetList || !JsonPath.IsEmpty() || !OutputAsset.IsEmpty() || !OutputJson.IsEmpty())
			{
				UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("-InPlace requires either -Asset or -AssetList and no JSON or output arguments."));
				return false;
			}
			FCleanupScope Scope;
			TArray<FString> Paths;
			if (!ParseCleanupScope(Params, Scope) || (bHasAssetList && !ReadAssetList(AssetList, Paths)))
			{
				return false;
			}
			if (!bHasAssetList)
			{
				if (!FPackageName::IsValidObjectPath(AssetPath))
				{
					UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Invalid object path '%s'."), *AssetPath);
					return false;
				}
				Paths.Add(AssetPath);
			}
			bool bSuccess = true;
			for (const FString& Path : Paths)
			{
				bSuccess = CleanExistingMaterial(Path, Scope, bArrange, bReroute) && bSuccess;
			}
			return bSuccess;
		}
		if (AssetPath.IsEmpty() == JsonPath.IsEmpty() || OutputAsset.IsEmpty() == OutputJson.IsEmpty()
			|| bHasAssetList
			|| (!AssetPath.IsEmpty() && !FPackageName::IsValidObjectPath(AssetPath))
			|| (!OutputAsset.IsEmpty() && !FPackageName::IsValidObjectPath(OutputAsset)))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Cleanup requires one source (-Asset or -Json) and one new destination (-OutputAsset or -OutputJson)."));
			return false;
		}
		FCleanupScope Scope;
		if (!ParseCleanupScope(Params, Scope))
		{
			return false;
		}

		const bool bFromJson = !JsonPath.IsEmpty();
		const FString SourcePath = bFromJson ? FPaths::ConvertRelativePathToFull(JsonPath) : AssetPath;
		UObject* Source = bFromJson ? LoadJsonMaterial(SourcePath) : LoadObject<UObject>(nullptr, *AssetPath);
		if (!Source || (!Source->IsA<UMaterial>() && !Source->IsA<UMaterialFunction>()))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Graph cleanup requires a Material or Material Function at '%s'."), *SourcePath);
			return false;
		}
		TStrongObjectPtr<UObject> Working(bFromJson ? Source
			: StaticDuplicateObject(Source, GetTransientPackage(), NAME_None, RF_AllFlags & ~(RF_Standalone | RF_Public)));
		Working->SetFlags(RF_Transient | RF_Transactional);
		UMaterialFunction* Function = Cast<UMaterialFunction>(Working.Get());
		TStrongObjectPtr<UMaterial> Preview(Function ? NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional) : nullptr);
		UMaterial& GraphMaterial = Function ? *Preview : *CastChecked<UMaterial>(Working.Get());
		int32 Moved = 0;
		int32 Rerouted = 0;
		if (!CleanMaterial(GraphMaterial, Function, Scope, bArrange, bReroute, Moved, Rerouted))
		{
			return false;
		}
		const FString Destination = OutputAsset.IsEmpty() ? FPaths::ConvertRelativePathToFull(OutputJson) : OutputAsset;
		const bool bSaved = OutputAsset.IsEmpty() ? SaveJsonMaterial(*Working, Destination) : SaveNewMaterial(*Working, Destination);
		if (bSaved)
		{
			UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Saved '%s' from '%s'. Moved %d nodes and rerouted %d wires."),
				*Destination, *SourcePath, Moved, Rerouted);
		}
		return bSaved;
	}

	bool ExportMaterial(const FString& AssetPath, const FString& JsonPath, bool bCheckRoundTrip)
	{
		UObject* Material = LoadObject<UObject>(nullptr, *AssetPath);
		if (!Material)
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not load Material '%s'."), *AssetPath);
			return false;
		}
		if (!SaveJsonMaterial(*Material, JsonPath, bCheckRoundTrip))
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Export failed for '%s'."), *AssetPath);
			return false;
		}
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Exported '%s' to '%s'."), *AssetPath, *JsonPath);
		return true;
	}
}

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
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("-run=MaterialCodec -Mode=Import -InPlace -Json=<file> -Asset=<existing object path> [-DryRun]"));
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("-run=MaterialCodec -Mode=Arrange|Reroute|Cleanup (-Asset=<object path> or -Json=<file>) (-OutputAsset=<new object path> or -OutputJson=<new file>) [-Graph=Root|<Composite GUID>] [-Nodes=<GUID,GUID,Output>]"));
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("-run=MaterialCodec -Mode=Arrange|Reroute|Cleanup -InPlace (-Asset=<object path> or -AssetList=<file>)"));
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("-run=MaterialCodec -Mode=Export -AssetList=<file> -JsonDir=<directory> [-CheckRoundTrip]"));
		return 0;
	}

	FString Mode;
	FString JsonPath;
	FString AssetPath;
	FParse::Value(*Params, TEXT("Mode="), Mode);
	FParse::Value(*Params, TEXT("-Json="), JsonPath);
	FParse::Value(*Params, TEXT("-Asset="), AssetPath);
	const bool bCleanup = Mode.Equals(TEXT("Cleanup"), ESearchCase::IgnoreCase);
	const bool bArrange = bCleanup || Mode.Equals(TEXT("Arrange"), ESearchCase::IgnoreCase);
	const bool bReroute = bCleanup || Mode.Equals(TEXT("Reroute"), ESearchCase::IgnoreCase);
	if (bArrange || bReroute)
	{
		return RunGraphCleanup(Params, AssetPath, JsonPath, bArrange, bReroute) ? 0 : 1;
	}
	const bool bExport = Mode.Equals(TEXT("Export"), ESearchCase::IgnoreCase);
	const bool bImport = Mode.Equals(TEXT("Import"), ESearchCase::IgnoreCase);
	const bool bValidate = Mode.Equals(TEXT("Validate"), ESearchCase::IgnoreCase);
	const bool bCheckRoundTrip = FParse::Param(*Params, TEXT("CheckRoundTrip"));
	FString AssetList;
	if (FParse::Value(*Params, TEXT("-AssetList="), AssetList))
	{
		FString Directory;
		TArray<FString> Paths;
		if (!bExport || !AssetPath.IsEmpty() || !JsonPath.IsEmpty()
			|| !FParse::Value(*Params, TEXT("-JsonDir="), Directory) || Directory.IsEmpty())
		{
			UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Batch export requires -Mode=Export -AssetList=<file> -JsonDir=<directory>."));
			return 1;
		}
		if (!ReadAssetList(AssetList, Paths))
		{
			return 1;
		}
		Directory = FPaths::ConvertRelativePathToFull(Directory);
		bool bSuccess = true;
		for (const FString& Path : Paths)
		{
			// Preserve the package path so identical asset names in different folders do not collide.
			const FString Destination = Directory / (Path.Mid(1) + TEXT(".json"));
			if (!IFileManager::Get().MakeDirectory(*FPaths::GetPath(Destination), true))
			{
				UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Could not create parent directory of '%s'."), *Destination);
				bSuccess = false;
				continue;
			}
			bSuccess = ExportMaterial(Path, Destination, bCheckRoundTrip) && bSuccess;
		}
		return bSuccess ? 0 : 1;
	}
	if ((!bExport && !bImport && !bValidate) || JsonPath.IsEmpty()
		|| ((bExport || bImport) && !FPackageName::IsValidObjectPath(AssetPath)))
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Use -Mode=Export|Validate|Import -Json=<file> and an Unreal object path in -Asset for export/import."));
		return 1;
	}
	JsonPath = FPaths::ConvertRelativePathToFull(JsonPath);

	if (bExport)
	{
		return ExportMaterial(AssetPath, JsonPath, bCheckRoundTrip) ? 0 : 1;
	}

	const bool bInPlace = FParse::Param(*Params, TEXT("InPlace"));
	const bool bDryRun = FParse::Param(*Params, TEXT("DryRun"));
	if (bImport && bInPlace)
	{
		const MaterialCodec::EUpdateMode ModeToRun = bDryRun ? MaterialCodec::EUpdateMode::Preview : MaterialCodec::EUpdateMode::Apply;
		return UpdateExistingMaterial(AssetPath, JsonPath, ModeToRun) ? 0 : 1;
	}
	if (bDryRun || bInPlace)
	{
		UE_LOG(LogMaterialCodecCommandlet, Error, TEXT("Use -Mode=Import -InPlace for in-place import, with -DryRun to preview."));
		return 1;
	}

	TStrongObjectPtr<UObject> Decoded(LoadJsonMaterial(JsonPath));
	if (!Decoded)
	{
		return 1;
	}
	if (bValidate)
	{
		UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Validated '%s'."), *JsonPath);
		return 0;
	}

	if (!SaveNewMaterial(*Decoded, AssetPath))
	{
		return 1;
	}
	UE_LOG(LogMaterialCodecCommandlet, Display, TEXT("Imported '%s' to '%s'."), *JsonPath, *AssetPath);
	return 0;
}
