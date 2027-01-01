#include "MaterialCodecUpdate.h"

#include "MaterialCodec.h"
#include "MaterialCodecProperties.h"

#include "Editor.h"
#include "MaterialEditingLibrary.h"
#include "MaterialShaderPrecompileMode.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "RHI.h"
#include "ScopedTransaction.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Serialization/JsonSerializer.h"
#include "ShaderCompiler.h"
#include "ShaderCompilerCore.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace MaterialCodec
{
const TCHAR UpdateTransactionContext[] = TEXT("MaterialCodec.UpdateAsset");

namespace
{
	using FJsonFields = TMap<FString, TSharedPtr<FJsonValue>>;
	using FExpressionsById = TMap<FGuid, UMaterialExpression*>;

	bool ReadDocument(const FString& Json, TSharedPtr<FJsonObject>& OutDocument)
	{
		return Json.Len() <= MaxDocumentBytes && FTCHARToUTF8(*Json).Length() <= MaxDocumentBytes
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), OutDocument) && OutDocument.IsValid();
	}

	bool ReadRevision(const UObject& Asset, const FString& Json, FString& OutRevision, FString& OutError)
	{
		FString PackageFile;
		FString DiskRevision = TEXT("unsaved");
		if (FPackageName::DoesPackageExist(Asset.GetPackage()->GetName(), &PackageFile))
		{
			const FMD5Hash FileHash = FMD5Hash::HashFile(*PackageFile);
			if (!FileHash.IsValid())
			{
				OutError = TEXT("The source asset's package could not be read for the revision check.");
				return false;
			}
			DiskRevision = LexToString(FileHash);
		}
		const FTCHARToUTF8 Bytes(*Json);
		OutRevision = FSHA1::HashBuffer(Bytes.Get(), Bytes.Length()).ToString() + TEXT(":") + DiskRevision;
		return true;
	}

	void DescribeChange(const FString& Path, const TSharedPtr<FJsonValue>& Before,
		const TSharedPtr<FJsonValue>& After, FAssetChanges& OutChanges)
	{
		if (!Before && !After)
		{
			return;
		}
		if (!Before || !After)
		{
			OutChanges.Entries.Add((Before ? TEXT("Removed ") : TEXT("Added ")) + Path);
		}
		else if (*Before != *After)
		{
			OutChanges.Entries.Add(TEXT("Changed ") + Path);
		}
	}

	void DescribeFields(const FString& Path, const FJsonFields& Before, const FJsonFields& After, FAssetChanges& OutChanges)
	{
		TArray<FString> Keys;
		Before.GetKeys(Keys);
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : After)
		{
			if (!Before.Contains(Field.Key))
			{
				Keys.Add(Field.Key);
			}
		}
		Keys.Sort();
		for (const FString& Key : Keys)
		{
			DescribeChange(Path + Key, Before.FindRef(Key), After.FindRef(Key), OutChanges);
		}
	}

	FJsonFields CopyFields(const FJsonObject& Object)
	{
		FJsonFields Fields;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Object.Values)
		{
			Fields.Add(Field.Key, Field.Value);
		}
		return Fields;
	}

	FJsonFields ReadFields(const FJsonObject& Document, const TCHAR* Key)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		return Document.TryGetObjectField(Key, Object) ? CopyFields(**Object) : FJsonFields();
	}

	FJsonFields IndexEntries(const FJsonObject& Document, const TCHAR* ArrayName, const TCHAR* Key)
	{
		FJsonFields Entries;
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		if (Document.TryGetArrayField(ArrayName, Items))
		{
			for (const TSharedPtr<FJsonValue>& Item : *Items)
			{
				const TSharedPtr<FJsonObject>& Entry = Item->AsObject();
				const TSharedPtr<FJsonValue> Id = Entry->TryGetField(Key);
				const FString Name = Id->Type == EJson::Number ? LexToString(static_cast<int32>(Id->AsNumber())) : Id->AsString();
				Entries.Add(Name, Item);
			}
		}
		return Entries;
	}

	void DescribeGraphChanges(const FJsonObject& Before, const FJsonObject& After, FAssetChanges& OutChanges)
	{
		const FJsonFields OldNodes = IndexEntries(Before, TEXT("nodes"), TEXT("id"));
		const FJsonFields NewNodes = IndexEntries(After, TEXT("nodes"), TEXT("id"));
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Node : OldNodes)
		{
			const TSharedPtr<FJsonValue> NewNode = NewNodes.FindRef(Node.Key);
			const FString Path = TEXT("node ") + Node.Key;
			if (!NewNode)
			{
				DescribeChange(Path, Node.Value, nullptr, OutChanges);
				DescribeFields(Path + TEXT(" input "), IndexEntries(*Node.Value->AsObject(), TEXT("links"), TEXT("input")), {}, OutChanges);
				continue;
			}
			FJsonFields OldFields = CopyFields(*Node.Value->AsObject());
			FJsonFields NewFields = CopyFields(*NewNode->AsObject());
			OldFields.Remove(TEXT("links"));
			NewFields.Remove(TEXT("links"));
			OldFields.Remove(TEXT("properties"));
			NewFields.Remove(TEXT("properties"));
			DescribeFields(Path + TEXT(" "), OldFields, NewFields, OutChanges);
			DescribeFields(Path + TEXT(" property "), ReadFields(*Node.Value->AsObject(), TEXT("properties")),
				ReadFields(*NewNode->AsObject(), TEXT("properties")), OutChanges);
			DescribeFields(Path + TEXT(" input "), IndexEntries(*Node.Value->AsObject(), TEXT("links"), TEXT("input")),
				IndexEntries(*NewNode->AsObject(), TEXT("links"), TEXT("input")), OutChanges);
		}
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Node : NewNodes)
		{
			if (!OldNodes.Contains(Node.Key))
			{
				const FString Path = TEXT("node ") + Node.Key;
				DescribeChange(Path, nullptr, Node.Value, OutChanges);
				DescribeFields(Path + TEXT(" input "), {}, IndexEntries(*Node.Value->AsObject(), TEXT("links"), TEXT("input")), OutChanges);
			}
		}
		const FJsonFields OldComments = IndexEntries(Before, TEXT("comments"), TEXT("id"));
		const FJsonFields NewComments = IndexEntries(After, TEXT("comments"), TEXT("id"));
		DescribeFields(TEXT("comment "), OldComments, NewComments, OutChanges);
		DescribeFields(TEXT("output connection "), ReadFields(Before, TEXT("outputs")), ReadFields(After, TEXT("outputs")), OutChanges);
		DescribeFields(TEXT("output constant "), ReadFields(Before, TEXT("constants")), ReadFields(After, TEXT("constants")), OutChanges);
	}

	FMaterialExpressionCollection* GetCollection(UObject& Asset)
	{
		if (UMaterial* Material = Cast<UMaterial>(&Asset))
		{
			return &Material->GetExpressionCollection();
		}
		if (UMaterialFunction* Function = Cast<UMaterialFunction>(&Asset))
		{
			return &Function->GetExpressionCollection();
		}
		return nullptr;
	}

	bool IndexExpressions(const FMaterialExpressionCollection& Collection, FExpressionsById& OutExpressions)
	{
		for (UMaterialExpression* Expression : Collection.Expressions)
		{
			if (!Expression || !Expression->GetMaterialExpressionId().IsValid()
				|| OutExpressions.Contains(Expression->GetMaterialExpressionId()))
			{
				return false;
			}
			OutExpressions.Add(Expression->GetMaterialExpressionId(), Expression);
		}
		for (UMaterialExpressionComment* Comment : Collection.EditorComments)
		{
			if (!Comment || !Comment->GetMaterialExpressionId().IsValid()
				|| OutExpressions.Contains(Comment->GetMaterialExpressionId()))
			{
				return false;
			}
			OutExpressions.Add(Comment->GetMaterialExpressionId(), Comment);
		}
		return true;
	}

	void AssignNewGraphIds(const UObject& Target, const FJsonObject& Document, FMaterialExpressionCollection& Collection)
	{
		// Use the same IDs in preview and apply, even when the author used symbolic IDs for new nodes.
		const FString Prefix = Target.GetPathName() + TEXT("/");
		const TArray<TSharedPtr<FJsonValue>>& Nodes = Document.GetArrayField(TEXT("nodes"));
		for (int32 Index = 0; Index < Nodes.Num(); ++Index)
		{
			const FString Id = Nodes[Index]->AsObject()->GetStringField(TEXT("id"));
			FGuid ParsedId;
			if (!FGuid::Parse(Id, ParsedId) || !ParsedId.IsValid())
			{
				Collection.Expressions[Index]->MaterialExpressionGuid = FGuid::NewDeterministicGuid(Prefix + TEXT("nodes/") + Id);
			}
		}
		const TArray<TSharedPtr<FJsonValue>>* Comments = nullptr;
		if (Document.TryGetArrayField(TEXT("comments"), Comments))
		{
			for (int32 Index = 0; Index < Comments->Num(); ++Index)
			{
				if (!(*Comments)[Index]->AsObject()->HasField(TEXT("id")))
				{
					Collection.EditorComments[Index]->MaterialExpressionGuid =
						FGuid::NewDeterministicGuid(Prefix + TEXT("comments/") + LexToString(Index));
				}
			}
		}
	}

	bool CheckGraphIdentity(UObject& Target, UObject& Decoded, FString& OutError)
	{
		FMaterialExpressionCollection* Original = GetCollection(Target);
		if (!Original)
		{
			return true;
		}
		FExpressionsById OldExpressions;
		FExpressionsById NewExpressions;
		if (!IndexExpressions(*Original, OldExpressions) || !IndexExpressions(*GetCollection(Decoded), NewExpressions))
		{
			OutError = TEXT("In-place updates require valid, unique node and comment GUIDs in both graphs.");
			return false;
		}
		for (const TPair<FGuid, UMaterialExpression*>& Node : NewExpressions)
		{
			UMaterialExpression* Old = OldExpressions.FindRef(Node.Key);
			if (Old && Old->GetClass() != Node.Value->GetClass())
			{
				OutError = FString::Printf(TEXT("Node %s changed type. Use a new ID for a replacement node."), *Node.Key.ToString());
				return false;
			}
			if (UMaterialFunction* Function = Cast<UMaterialFunction>(&Target))
			{
				if (const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Node.Value))
				{
					if (Call->MaterialFunction->IsDependent(Function))
					{
						OutError = TEXT("The update would create a recursive material function dependency.");
						return false;
					}
				}
			}
		}
		return true;
	}

	bool HasSameFunctionPins(const UMaterialFunction& Before, const UMaterialFunction& After)
	{
		TArray<FFunctionExpressionInput> OldInputs;
		TArray<FFunctionExpressionOutput> OldOutputs;
		TArray<FFunctionExpressionInput> NewInputs;
		TArray<FFunctionExpressionOutput> NewOutputs;
		Before.GetInputsAndOutputs(OldInputs, OldOutputs);
		After.GetInputsAndOutputs(NewInputs, NewOutputs);
		if (OldInputs.Num() != NewInputs.Num() || OldOutputs.Num() != NewOutputs.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < OldInputs.Num(); ++Index)
		{
			const UMaterialExpressionFunctionInput* OldPin = OldInputs[Index].ExpressionInput;
			const UMaterialExpressionFunctionInput* NewPin = NewInputs[Index].ExpressionInput;
			if (OldPin->Id != NewPin->Id || OldPin->InputName != NewPin->InputName
				|| OldPin->InputType != NewPin->InputType || OldPin->SortPriority != NewPin->SortPriority)
			{
				return false;
			}
		}
		for (int32 Index = 0; Index < OldOutputs.Num(); ++Index)
		{
			UMaterialExpressionFunctionOutput* OldPin = OldOutputs[Index].ExpressionOutput;
			UMaterialExpressionFunctionOutput* NewPin = NewOutputs[Index].ExpressionOutput;
			if (OldPin->Id != NewPin->Id || OldPin->OutputName != NewPin->OutputName || OldPin->SortPriority != NewPin->SortPriority
				|| OldPin->GetOutputValueType(0) != NewPin->GetOutputValueType(0))
			{
				return false;
			}
		}
		return true;
	}

	void CopyEncodedProperties(UObject& Target, const UObject& Source, const FName SkippedProperty = NAME_None)
	{
		for (TFieldIterator<FProperty> It(Target.GetClass()); It; ++It)
		{
			const FProperty& Property = **It;
			if (Property.GetFName() != SkippedProperty && IsEncodedProperty(Property)
				&& !Property.Identical_InContainer(&Target, &Source))
			{
				Property.CopyCompleteValue_InContainer(&Target, &Source);
			}
		}
	}

	void CopyExpression(UMaterialExpression& Target, const UMaterialExpression& Source, const TMap<UObject*, UObject*>& Replacements)
	{
		// Native graph structure (including reflected inputs and dynamic pin data) lives alongside editable properties.
		const TSet<FName> IdentityFields
		{
			GET_MEMBER_NAME_CHECKED(UMaterialExpression, MaterialExpressionGuid), GET_MEMBER_NAME_CHECKED(UMaterialExpression, Material),
			GET_MEMBER_NAME_CHECKED(UMaterialExpression, Function), TEXT("ExpressionGUID"), TEXT("VariableGuid")
		};
		for (TFieldIterator<FProperty> It(Target.GetClass()); It; ++It)
		{
			const FProperty& Property = **It;
			if (!Property.HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated | CPF_InstancedReference)
				&& !IdentityFields.Contains(Property.GetFName())
				&& (!Property.HasAnyPropertyFlags(CPF_Edit) || IsEncodedProperty(Property))
				&& !Property.Identical_InContainer(&Target, &Source))
			{
				Property.CopyCompleteValue_InContainer(&Target, &Source);
			}
		}
		const FArchiveReplaceObjectRef<UObject> ReplaceReferences(&Target, Replacements,
			EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
	}

	UMaterialExpression* FindOrCreateExpression(UObject& Asset, UMaterialExpression& Source, const FExpressionsById& Existing)
	{
		const FGuid Id = Source.GetMaterialExpressionId();
		if (UMaterialExpression* Expression = Existing.FindRef(Id))
		{
			Expression->SetFlags(RF_Transactional);
			Expression->Modify(false);
			return Expression;
		}
		UMaterialExpression* Expression = NewObject<UMaterialExpression>(&Asset, Source.GetClass(), NAME_None, RF_Transactional);
		Expression->Material = Cast<UMaterial>(&Asset);
		Expression->Function = Cast<UMaterialFunction>(&Asset);
		Expression->MaterialExpressionGuid = Id;
		Expression->UpdateParameterGuid(false, false);
		return Expression;
	}

	void CopyGraph(UObject& Target, UObject& Source)
	{
		FMaterialExpressionCollection& Destination = *GetCollection(Target);
		const FMaterialExpressionCollection& Original = *GetCollection(Source);
		FExpressionsById Existing;
		IndexExpressions(Destination, Existing);

		TMap<UObject*, UObject*> Replacements;
		FMaterialExpressionCollection Updated;
		for (UMaterialExpression* Expression : Original.Expressions)
		{
			UMaterialExpression* NewExpression = FindOrCreateExpression(Target, *Expression, Existing);
			Replacements.Add(Expression, NewExpression);
			Updated.Expressions.Add(NewExpression);
		}
		for (UMaterialExpressionComment* Comment : Original.EditorComments)
		{
			UMaterialExpressionComment* NewComment = CastChecked<UMaterialExpressionComment>(FindOrCreateExpression(Target, *Comment, Existing));
			Replacements.Add(Comment, NewComment);
			Updated.EditorComments.Add(NewComment);
		}
		for (const TPair<UObject*, UObject*>& Entry : Replacements)
		{
			CopyExpression(*CastChecked<UMaterialExpression>(Entry.Value), *CastChecked<UMaterialExpression>(Entry.Key), Replacements);
		}
		// Resolve reroute GUIDs again after every declaration has been copied.
		for (UMaterialExpression* Expression : Updated.Expressions)
		{
			if (UMaterialExpressionNamedRerouteUsage* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(Expression))
			{
				Usage->SetDeclaration(Usage->Declaration);
			}
		}
		Destination = MoveTemp(Updated);

		if (UMaterial* Material = Cast<UMaterial>(&Target))
		{
			UMaterial& SourceMaterial = *CastChecked<UMaterial>(&Source);
			for (int32 Index = 0; Index < MP_MAX; ++Index)
			{
				const EMaterialProperty Property = static_cast<EMaterialProperty>(Index);
				FExpressionInput* Input = Material->GetExpressionInputForProperty(Property);
				const FExpressionInput* SourceInput = SourceMaterial.GetExpressionInputForProperty(Property);
				if (Input && SourceInput)
				{
					*Input = *SourceInput;
					Input->Expression = Cast<UMaterialExpression>(Replacements.FindRef(SourceInput->Expression));
				}
			}
			CopyOutputConstants(*Material, SourceMaterial);
		}
	}

	void CopyAsset(UObject& Target, UObject& Source, bool bGraphChanged)
	{
		Target.SetFlags(RF_Transactional);
		Target.Modify(false);
		if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(&Target))
		{
			UMaterialInstanceConstant& SourceInstance = *CastChecked<UMaterialInstanceConstant>(&Source);
			Instance->GetEditorOnlyData()->SetFlags(RF_Transactional);
			Instance->GetEditorOnlyData()->Modify(false);
			CopyEncodedProperties(Target, Source, GET_MEMBER_NAME_CHECKED(UMaterialInstance, Parent));
			if (Instance->Parent != SourceInstance.Parent)
			{
				Instance->SetParentEditorOnly(SourceInstance.Parent, false);
			}
			Instance->SetPermutationParameters(SourceInstance.GetStaticParameters(), SourceInstance.BasePropertyOverrides);
			return;
		}

		CopyEncodedProperties(Target, Source);
		UMaterial* Material = Cast<UMaterial>(&Target);
		UObject& EditorData = Material ? static_cast<UObject&>(*Material->GetEditorOnlyData())
			: *CastChecked<UMaterialFunction>(&Target)->GetEditorOnlyData();
		UObject& SourceEditorData = Material ? static_cast<UObject&>(*CastChecked<UMaterial>(&Source)->GetEditorOnlyData())
			: *CastChecked<UMaterialFunction>(&Source)->GetEditorOnlyData();
		EditorData.SetFlags(RF_Transactional);
		EditorData.Modify(false);
		CopyEncodedProperties(EditorData, SourceEditorData);
		if (bGraphChanged)
		{
			CopyGraph(Target, Source);
		}
	}

	bool CompileMaterial(UMaterial& Material, UMaterialInstanceConstant* Instance, FString& OutError)
	{
		if (!AllowShaderCompiling() || !GShaderCompilingManager || GShaderCompilingManager->IsShaderCompilationSkipped()
			|| GMaxRHIShaderPlatform == SP_NumPlatforms)
		{
			OutError = TEXT("Shader compilation is unavailable in this editor session.");
			return false;
		}

		FMaterialResource* Resource = new FMaterialResource();
		Resource->SetMaterial(&Material, Instance, GMaxRHIShaderPlatform, GetCurrentMaterialQualityLevelChecked());
		const bool bCached = Resource->CacheShaders(EMaterialShaderPrecompileMode::Background);
		if (bCached && !Resource->IsGameThreadShaderMapComplete())
		{
			Resource->SubmitCompileJobs_GameThread(EShaderCompileJobPriority::High);
		}
		Resource->FinishCompilation();
		const bool bCompiled = bCached && Resource->GetGameThreadShaderMap() && Resource->GetCompileErrors().IsEmpty()
			&& Resource->IsGameThreadShaderMapComplete();
		if (!bCompiled)
		{
			OutError = FString::Join(Resource->GetCompileErrors(), TEXT("\n"));
			if (OutError.IsEmpty())
			{
				OutError = TEXT("The shader compiler did not produce a shader map for the temporary material.");
			}
		}
		// The resource can still have references in queued render commands after FinishCompilation.
		TArray<FMaterialResource*> Resources{ Resource };
		FMaterial::DeferredDeleteArray(Resources);
		return bCompiled;
	}

	bool CompileAsset(UObject& Asset, FString& OutError)
	{
		if (UMaterial* Material = Cast<UMaterial>(&Asset))
		{
			Material->StateId = FGuid::NewGuid();
			Material->UpdateCachedExpressionData();
			return CompileMaterial(*Material, nullptr, OutError);
		}
		if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(&Asset))
		{
			Instance->UpdateStaticPermutation();
			return CompileMaterial(*Instance->GetMaterial(), Instance, OutError);
		}

		UMaterialFunction& Function = *CastChecked<UMaterialFunction>(&Asset);
		bool bHasOutput = false;
		for (UMaterialExpression* Expression : Function.GetExpressions())
		{
			UMaterialExpressionFunctionOutput* Output = Cast<UMaterialExpressionFunctionOutput>(Expression);
			if (!Output)
			{
				continue;
			}
			bHasOutput = true;
			TStrongObjectPtr<UMaterial> Preview(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
			Preview->bIsPreviewMaterial = true;
			Preview->MaterialDomain = Function.PreviewMaterialDomain;
			Preview->bEnableNewHLSLGenerator = Function.bEnableNewHLSLGenerator;
			Preview->bEnableNewHLSLGeneratorOverridden = Function.bEnableNewHLSLGeneratorOverridden;
			Preview->MaterialTranslatorProfile = Function.MaterialTranslatorProfile;
			Preview->bMaterialTranslatorProfileOverridden = Function.bMaterialTranslatorProfileOverridden;
			Preview->AssignExpressionCollection(Function.GetExpressionCollection());
			Output->ConnectToPreviewMaterial(Preview.Get(), 0);
			Preview->UpdateCachedExpressionData();
			if (!CompileMaterial(*Preview, nullptr, OutError))
			{
				OutError = FString::Printf(TEXT("Function output '%s': %s"), *Output->OutputName.ToString(), *OutError);
				return false;
			}
		}
		if (!bHasOutput)
		{
			OutError = TEXT("A Material Function needs an output to validate its shader before applying.");
		}
		return bHasOutput;
	}
}

FString FAssetChanges::ToString() const
{
	return IsEmpty() ? TEXT("No changes.") : FString::Join(Entries, TEXT("\n"));
}

bool ExportForUpdate(UObject& Asset, FString& OutJson, FString& OutError)
{
	FString Json;
	FString Revision;
	TSharedPtr<FJsonObject> Document;
	if (!Export(Asset, Json, OutError) || !ReadRevision(Asset, Json, Revision, OutError))
	{
		return false;
	}
	if (!ReadDocument(Json, Document))
	{
		OutError = TEXT("The exported document could not be read.");
		return false;
	}
	const TSharedRef<FJsonObject> Source = MakeShared<FJsonObject>();
	Source->SetStringField(TEXT("asset"), Asset.GetPathName());
	Source->SetStringField(TEXT("revision"), Revision);
	Document->SetObjectField(TEXT("source"), Source);
	OutJson.Reset();
	const TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&OutJson);
	if (!FJsonSerializer::Serialize(Document.ToSharedRef(), Writer) || FTCHARToUTF8(*OutJson).Length() > MaxDocumentBytes)
	{
		OutError = TEXT("The editable export exceeds the JSON size limit.");
		return false;
	}
	return true;
}

void RefreshUpdatedAsset(UObject& Asset)
{
	if (UMaterial* Material = Cast<UMaterial>(&Asset))
	{
		FMaterialUpdateContext Context;
		Context.AddMaterial(Material);
		Material->PreEditChange(nullptr);
		Material->PostEditChange();
	}
	else if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(&Asset))
	{
		UMaterialEditingLibrary::UpdateMaterialInstance(Instance);
	}
	else if (UMaterialFunction* Function = Cast<UMaterialFunction>(&Asset))
	{
		UMaterialEditingLibrary::UpdateMaterialFunction(Function);
	}
}

bool UpdateAsset(UObject& Asset, const FString& Json, EUpdateMode Mode, FAssetChanges& OutChanges, FString& OutError)
{
	OutChanges.Entries.Reset();
	OutError.Reset();
	TSharedPtr<FJsonObject> Requested;
	if (!ReadDocument(Json, Requested))
	{
		OutError = TEXT("Invalid MaterialCodec JSON or document larger than 16 MiB.");
		return false;
	}
	const TSharedPtr<FJsonObject>* Source = nullptr;
	FString Path;
	FString ExpectedRevision;
	if (!Requested->TryGetObjectField(TEXT("source"), Source) || !(*Source)->TryGetStringField(TEXT("asset"), Path)
		|| !(*Source)->TryGetStringField(TEXT("revision"), ExpectedRevision))
	{
		OutError = TEXT("In-place updates require source metadata. Export the current asset again before editing.");
		return false;
	}
	if (!Path.Equals(Asset.GetPathName(), ESearchCase::IgnoreCase))
	{
		OutError = FString::Printf(TEXT("This document was exported from '%s'. Select that exact asset."), *Path);
		return false;
	}
	Asset.GetPackage()->FullyLoad();
	FString CurrentJson;
	FString CurrentRevision;
	if (!Export(Asset, CurrentJson, OutError) || !ReadRevision(Asset, CurrentJson, CurrentRevision, OutError))
	{
		return false;
	}
	if (CurrentRevision != ExpectedRevision)
	{
		OutError = TEXT("The asset or its package has changed since export. Export it again and reapply your edits to the new JSON.");
		return false;
	}
	TStrongObjectPtr<UObject> Decoded(Decode(Json, OutError));
	if (!Decoded)
	{
		return false;
	}
	if (Asset.GetClass() != Decoded->GetClass())
	{
		OutError = TEXT("An in-place update requires the existing asset and JSON to have the same material class.");
		return false;
	}
	if (FMaterialExpressionCollection* Collection = GetCollection(*Decoded))
	{
		AssignNewGraphIds(Asset, *Requested, *Collection);
	}
	if (const UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(Decoded.Get()))
	{
		if (Instance->Parent == &Asset || Instance->Parent->IsDependent(CastChecked<UMaterialInterface>(&Asset)))
		{
			OutError = TEXT("The parent change would create a material instance inheritance cycle.");
			return false;
		}
	}
	if (const UMaterialFunction* Function = Cast<UMaterialFunction>(&Asset))
	{
		if (!HasSameFunctionPins(*Function, *CastChecked<UMaterialFunction>(Decoded.Get())))
		{
			OutError = TEXT("In-place function updates require an unchanged input and output signature to protect existing callers.");
			return false;
		}
	}
	if (!CheckGraphIdentity(Asset, *Decoded, OutError))
	{
		return false;
	}

	FString NormalizedJson;
	const FString Name = Asset.GetName();
	if (!Export(*Decoded, NormalizedJson, OutError, &Name))
	{
		return false;
	}
	if (CurrentJson == NormalizedJson)
	{
		return true;
	}
	TSharedPtr<FJsonObject> Before;
	TSharedPtr<FJsonObject> After;
	if (!ReadDocument(CurrentJson, Before) || !ReadDocument(NormalizedJson, After))
	{
		OutError = TEXT("The material documents could not be compared.");
		return false;
	}
	DescribeGraphChanges(*Before, *After, OutChanges);
	bool bGraphChanged = !OutChanges.IsEmpty();
	if (!bGraphChanged)
	{
		DescribeChange(TEXT("node order"), Before->TryGetField(TEXT("nodes")), After->TryGetField(TEXT("nodes")), OutChanges);
		DescribeChange(TEXT("comment order"), Before->TryGetField(TEXT("comments")), After->TryGetField(TEXT("comments")), OutChanges);
		bGraphChanged = !OutChanges.IsEmpty();
	}
	DescribeFields(TEXT("setting "), ReadFields(*Before, TEXT("settings")), ReadFields(*After, TEXT("settings")), OutChanges);
	DescribeFields(TEXT("editor setting "), ReadFields(*Before, TEXT("editorSettings")), ReadFields(*After, TEXT("editorSettings")), OutChanges);
	DescribeFields(TEXT("static parameter data "), ReadFields(*Before, TEXT("staticParameters")), ReadFields(*After, TEXT("staticParameters")), OutChanges);
	if (Mode == EUpdateMode::Preview || OutChanges.IsEmpty())
	{
		return true;
	}

	{
		// Decode and validate in isolation. A material that fails to compile never reaches the live asset or undo history.
		TGuardValue<ITransaction*> DisableTransactions(GUndo, nullptr);
		TStrongObjectPtr<UObject> Staged(StaticDuplicateObject(&Asset, GetTransientPackage(), NAME_None,
			RF_AllFlags & ~(RF_Public | RF_Standalone)));
		Staged->SetFlags(RF_Transient);
		CopyAsset(*Staged, *Decoded, bGraphChanged);
		if (!CompileAsset(*Staged, OutError))
		{
			OutError = TEXT("The edited material failed shader validation.\n") + OutError;
			return false;
		}
	}
	if (!Export(Asset, CurrentJson, OutError) || !ReadRevision(Asset, CurrentJson, CurrentRevision, OutError)
		|| CurrentRevision != ExpectedRevision)
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("The asset or package changed during shader validation. Export the latest asset again.");
		}
		return false;
	}

	const FScopedTransaction ApplyTransaction(UpdateTransactionContext, NSLOCTEXT("MaterialCodec", "ApplyJson", "Apply MaterialCodec JSON"),
		&Asset, Mode == EUpdateMode::ApplyWithUndo);
	if (Mode == EUpdateMode::ApplyWithUndo && !ApplyTransaction.IsOutstanding())
	{
		OutError = TEXT("The editor could not start an undo transaction for the material update.");
		return false;
	}
	CopyAsset(Asset, *Decoded, bGraphChanged);
	RefreshUpdatedAsset(Asset);
	Asset.MarkPackageDirty();
	return true;
}
}

