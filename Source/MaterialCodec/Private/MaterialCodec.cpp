#include "MaterialCodec.h"
#include "MaterialCodecProperties.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Misc/PackageName.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace MaterialCodec
{
namespace
{
	constexpr int32 SchemaVersion = 1;
	constexpr int32 MaxNodes = 4096;
	constexpr int32 MaxIdLength = 128;

	// Keep creation restricted to known native nodes with straightforward property and pin layouts.
	const TSet<FString> NodeTypes
	{
		TEXT("Constant"), TEXT("Constant2Vector"), TEXT("Constant3Vector"), TEXT("Constant4Vector"),
		TEXT("ScalarParameter"), TEXT("VectorParameter"), TEXT("StaticBool"), TEXT("StaticBoolParameter"),
		TEXT("StaticSwitch"), TEXT("StaticSwitchParameter"), TEXT("TextureSample"), TEXT("TextureObject"),
		TEXT("TextureSampleParameter2D"), TEXT("TextureSampleParameterCube"), TEXT("TextureObjectParameter"),
		TEXT("TextureCoordinate"), TEXT("Add"), TEXT("Subtract"), TEXT("Multiply"), TEXT("Divide"),
		TEXT("Power"), TEXT("LinearInterpolate"), TEXT("Clamp"), TEXT("Saturate"), TEXT("Min"), TEXT("Max"),
		TEXT("Abs"), TEXT("OneMinus"), TEXT("SquareRoot"), TEXT("Normalize"), TEXT("DotProduct"),
		TEXT("CrossProduct"), TEXT("ComponentMask"), TEXT("StaticComponentMaskParameter"), TEXT("AppendVector"),
		TEXT("Frac"), TEXT("Fmod"), TEXT("Floor"), TEXT("Ceil"), TEXT("Round"), TEXT("Sign"), TEXT("Step"),
		TEXT("SmoothStep"), TEXT("Sine"), TEXT("Cosine"), TEXT("Time"), TEXT("Panner"), TEXT("Rotator"),
		TEXT("If"), TEXT("Fresnel"), TEXT("Desaturation"), TEXT("VertexColor"), TEXT("WorldPosition"),
		TEXT("PixelNormalWS"), TEXT("VertexNormalWS"), TEXT("CameraVectorWS"), TEXT("CameraPositionWS"),
		TEXT("ObjectPositionWS"), TEXT("ObjectRadius"), TEXT("ActorPositionWS"), TEXT("ReflectionVectorWS"),
		TEXT("Transform"), TEXT("TransformPosition"), TEXT("ScreenPosition"), TEXT("SceneDepth"),
		TEXT("PixelDepth"), TEXT("DepthFade"), TEXT("SceneTexture"), TEXT("TwoSidedSign"), TEXT("Reroute"),
		TEXT("MakeMaterialAttributes"), TEXT("BreakMaterialAttributes"), TEXT("BlendMaterialAttributes"),
		TEXT("MaterialFunctionCall")
	};

	struct FNode
	{
		FString Id;
		UMaterialExpression* Expression = nullptr;
		TSharedPtr<FJsonObject> Json;
		TArray<int32> Dependents;
		int32 Incoming = 0;
	};

	using FNodeIds = TMap<const UMaterialExpression*, FString>;
	using FNodeIndices = TMap<FString, int32>;

	UClass* FindNodeClass(const FString& Type)
	{
		if (!NodeTypes.Contains(Type))
		{
			return nullptr;
		}
		return FindObject<UClass>(nullptr, *(TEXT("/Script/Engine.MaterialExpression") + Type));
	}

	FString PinName(FName Name)
	{
		return Name.IsNone() ? FString() : Name.ToString();
	}

	TArray<TSharedPtr<FJsonValue>> DescribePins(UMaterialExpression& Expression, bool bInputs)
	{
		TArray<TSharedPtr<FJsonValue>> Names;
		if (bInputs)
		{
			for (int32 Index = 0; Expression.GetInput(Index); ++Index)
			{
				Names.Add(MakeShared<FJsonValueString>(PinName(Expression.GetInputName(Index))));
			}
		}
		else
		{
			for (const FExpressionOutput& Output : Expression.GetOutputs())
			{
				Names.Add(MakeShared<FJsonValueString>(PinName(Output.OutputName)));
			}
		}
		return Names;
	}

	bool CheckPinNames(const FJsonObject& Json, const TCHAR* Key, const TArray<TSharedPtr<FJsonValue>>& Actual)
	{
		if (!Json.HasField(Key))
		{
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* Expected = nullptr;
		if (!Json.TryGetArrayField(Key, Expected) || Expected->Num() != Actual.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < Actual.Num(); ++Index)
		{
			const TSharedPtr<FJsonValue>& Name = (*Expected)[Index];
			if (Name->Type != EJson::String || Name->AsString() != Actual[Index]->AsString())
			{
				return false;
			}
		}
		return true;
	}

	TSharedPtr<FJsonObject> WriteLink(const FExpressionInput& Input, const FNodeIds& Ids)
	{
		const FString* Id = Ids.Find(Input.Expression);
		if (!Id || !Input.Expression->GetOutputs().IsValidIndex(Input.OutputIndex))
		{
			return nullptr;
		}
		TSharedRef<FJsonObject> Link = MakeShared<FJsonObject>();
		Link->SetStringField(TEXT("node"), *Id);
		Link->SetNumberField(TEXT("output"), Input.OutputIndex);

		const FExpressionOutput& Output = Input.Expression->GetOutputs()[Input.OutputIndex];
		if (Input.Mask != Output.Mask || Input.MaskR != Output.MaskR || Input.MaskG != Output.MaskG
			|| Input.MaskB != Output.MaskB || Input.MaskA != Output.MaskA)
		{
			Link->SetArrayField(TEXT("mask"), {
				MakeShared<FJsonValueBoolean>(Input.Mask != 0), MakeShared<FJsonValueBoolean>(Input.MaskR != 0),
				MakeShared<FJsonValueBoolean>(Input.MaskG != 0), MakeShared<FJsonValueBoolean>(Input.MaskB != 0),
				MakeShared<FJsonValueBoolean>(Input.MaskA != 0)
			});
		}
		return Link;
	}

	bool ReadLink(const FJsonObject& Link, FExpressionInput& Input, const FNodeIndices& Indices,
		TArray<FNode>& Nodes, int32 Target)
	{
		FString Id;
		int32 OutputIndex = INDEX_NONE;
		if (!Link.TryGetStringField(TEXT("node"), Id) || !ReadInt(Link.TryGetField(TEXT("output")), OutputIndex))
		{
			return false;
		}
		const int32* Source = Indices.Find(Id);
		if (!Source || !Nodes[*Source].Expression->GetOutputs().IsValidIndex(OutputIndex))
		{
			return false;
		}
		Input.Connect(OutputIndex, Nodes[*Source].Expression);
		if (Link.HasField(TEXT("mask")))
		{
			const TArray<TSharedPtr<FJsonValue>>* Mask = nullptr;
			if (!Link.TryGetArrayField(TEXT("mask"), Mask) || Mask->Num() != 5)
			{
				return false;
			}
			bool Flags[5];
			for (int32 Index = 0; Index < 5; ++Index)
			{
				if ((*Mask)[Index]->Type != EJson::Boolean || !(*Mask)[Index]->TryGetBool(Flags[Index]))
				{
					return false;
				}
			}
			Input.SetMask(Flags[0], Flags[1], Flags[2], Flags[3], Flags[4]);
		}
		if (Target != INDEX_NONE)
		{
			++Nodes[Target].Incoming;
			Nodes[*Source].Dependents.Add(Target);
		}
		return true;
	}

	bool IsAcyclic(TArray<FNode>& Nodes)
	{
		TArray<int32> Ready;
		for (int32 Index = 0; Index < Nodes.Num(); ++Index)
		{
			if (Nodes[Index].Incoming == 0)
			{
				Ready.Add(Index);
			}
		}
		for (int32 Index = 0; Index < Ready.Num(); ++Index)
		{
			for (int32 Dependent : Nodes[Ready[Index]].Dependents)
			{
				if (--Nodes[Dependent].Incoming == 0)
				{
					Ready.Add(Dependent);
				}
			}
		}
		return Ready.Num() == Nodes.Num();
	}

	template<typename Callback>
	bool VisitConstants(UMaterialEditorOnlyData& Data, Callback&& Visit)
	{
		if (!Visit(TEXT("MP_EmissiveColor"), Data.EmissiveColor)
			|| !Visit(TEXT("MP_Opacity"), Data.Opacity) || !Visit(TEXT("MP_OpacityMask"), Data.OpacityMask)
			|| !Visit(TEXT("MP_BaseColor"), Data.BaseColor) || !Visit(TEXT("MP_Metallic"), Data.Metallic)
			|| !Visit(TEXT("MP_Specular"), Data.Specular) || !Visit(TEXT("MP_Roughness"), Data.Roughness)
			|| !Visit(TEXT("MP_Anisotropy"), Data.Anisotropy) || !Visit(TEXT("MP_Normal"), Data.Normal)
			|| !Visit(TEXT("MP_Tangent"), Data.Tangent) || !Visit(TEXT("MP_WorldPositionOffset"), Data.WorldPositionOffset)
			|| !Visit(TEXT("MP_Displacement"), Data.Displacement) || !Visit(TEXT("MP_SubsurfaceColor"), Data.SubsurfaceColor)
			|| !Visit(TEXT("MP_CustomData0"), Data.ClearCoat) || !Visit(TEXT("MP_CustomData1"), Data.ClearCoatRoughness)
			|| !Visit(TEXT("MP_AmbientOcclusion"), Data.AmbientOcclusion) || !Visit(TEXT("MP_Refraction"), Data.Refraction)
			|| !Visit(TEXT("MP_PixelDepthOffset"), Data.PixelDepthOffset) || !Visit(TEXT("MP_SurfaceThickness"), Data.SurfaceThickness))
		{
			return false;
		}
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Data.CustomizedUVs); ++Index)
		{
			const FString Key = FString::Printf(TEXT("MP_CustomizedUVs%d"), Index);
			if (!Visit(*Key, Data.CustomizedUVs[Index]))
			{
				return false;
			}
		}
		return true;
	}

	TSharedPtr<FJsonValue> WriteConstant(float Number)
	{
		if (!FMath::IsFinite(Number))
		{
			return nullptr;
		}
		return MakeShared<FJsonValueNumber>(Number);
	}

	template<typename T>
	UScriptStruct* GetConstantComponents()
	{
		if constexpr (std::is_same_v<T, FVector2f> || std::is_same_v<T, FVector3f>)
		{
			return TVariantStructure<T>::Get();
		}
		else
		{
			return TBaseStructure<T>::Get();
		}
	}

	template<typename T>
	TSharedPtr<FJsonValue> WriteConstant(const T& Value)
	{
		return WriteComponents(GetConstantComponents<T>(), &Value);
	}

	bool ReadConstant(const TSharedPtr<FJsonValue>& Value, float& Number)
	{
		double Raw;
		if (Value->Type != EJson::Number || !Value->TryGetNumber(Raw) || !FMath::IsFinite(Raw) || FMath::Abs(Raw) > MAX_flt)
		{
			return false;
		}
		Number = static_cast<float>(Raw);
		return true;
	}

	template<typename T>
	bool ReadConstant(const TSharedPtr<FJsonValue>& Json, T& Value)
	{
		return ReadComponents(GetConstantComponents<T>(), &Value, Json);
	}
}

bool Export(UMaterial& Material, FString& Json, FString& Error)
{
	Json.Reset();
	Error.Reset();
	if (Material.GetExpressions().Num() > MaxNodes)
	{
		Error = TEXT("The material has too many nodes.");
		return false;
	}
	if (Material.GetExpressionCollection().ExpressionExecBegin || Material.GetExpressionCollection().ExpressionExecEnd)
	{
		Error = TEXT("Execution wires are unsupported.");
		return false;
	}

	FNodeIds Ids;
	TSet<FString> UsedIds;
	for (UMaterialExpression* Expression : Material.GetExpressions())
	{
		if (!Expression)
		{
			continue;
		}
		FString Type = Expression->GetClass()->GetName();
		Type.RemoveFromStart(TEXT("MaterialExpression"));
		if (FindNodeClass(Type) != Expression->GetClass() || Expression->SubgraphExpression)
		{
			Error = FString::Printf(TEXT("Unsupported node '%s' at (%d, %d)."), *Type,
				Expression->MaterialExpressionEditorX, Expression->MaterialExpressionEditorY);
			return false;
		}
		FString Id = Expression->GetMaterialExpressionId().ToString(EGuidFormats::DigitsWithHyphensLower);
		if (!Expression->GetMaterialExpressionId().IsValid() || UsedIds.Contains(Id))
		{
			Id = FString::Printf(TEXT("node-%d"), Ids.Num() + 1);
		}
		Ids.Add(Expression, Id);
		UsedIds.Add(Id);
	}

	TArray<TSharedPtr<FJsonValue>> JsonNodes;
	for (UMaterialExpression* Expression : Material.GetExpressions())
	{
		if (!Expression)
		{
			continue;
		}
		TSharedRef<FJsonObject> Node = MakeShared<FJsonObject>();
		FString Type = Expression->GetClass()->GetName();
		Type.RemoveFromStart(TEXT("MaterialExpression"));
		const FString& Id = Ids.FindChecked(Expression);
		Node->SetStringField(TEXT("id"), Id);
		Node->SetStringField(TEXT("type"), Type);
		Node->SetNumberField(TEXT("x"), Expression->MaterialExpressionEditorX);
		Node->SetNumberField(TEXT("y"), Expression->MaterialExpressionEditorY);
		const TSharedPtr<FJsonObject> NodeProperties = WriteProperties(*Expression, Error);
		if (!NodeProperties)
		{
			Error = FString::Printf(TEXT("Node '%s': %s"), *Id, *Error);
			return false;
		}
		Node->SetObjectField(TEXT("properties"), NodeProperties);
		Node->SetArrayField(TEXT("inputNames"), DescribePins(*Expression, true));
		Node->SetArrayField(TEXT("outputNames"), DescribePins(*Expression, false));

		TArray<TSharedPtr<FJsonValue>> Links;
		for (int32 Index = 0; const FExpressionInput* Input = Expression->GetInput(Index); ++Index)
		{
			if (!Input->IsConnected())
			{
				continue;
			}
			TSharedPtr<FJsonObject> Link = WriteLink(*Input, Ids);
			if (!Link)
			{
				Error = FString::Printf(TEXT("Invalid source for input %d of node '%s'."), Index, *Id);
				return false;
			}
			Link->SetNumberField(TEXT("input"), Index);
			Links.Add(MakeShared<FJsonValueObject>(Link));
		}
		Node->SetArrayField(TEXT("links"), MoveTemp(Links));
		JsonNodes.Add(MakeShared<FJsonValueObject>(Node));
	}

	TSharedRef<FJsonObject> Roots = MakeShared<FJsonObject>();
	const UEnum* Properties = StaticEnum<EMaterialProperty>();
	for (int32 Index = 0; Index < MP_MAX; ++Index)
	{
		const FExpressionInput* Input = Material.GetExpressionInputForProperty(static_cast<EMaterialProperty>(Index));
		if (!Input || !Input->IsConnected())
		{
			continue;
		}
		const FString Name = Properties->GetNameStringByValue(Index);
		TSharedPtr<FJsonObject> Link = WriteLink(*Input, Ids);
		if (!Link)
		{
			Error = FString::Printf(TEXT("Invalid source for material output '%s'."), *Name);
			return false;
		}
		Roots->SetObjectField(Name, Link);
	}

	TSharedRef<FJsonObject> Constants = MakeShared<FJsonObject>();
	const bool bValidConstants = VisitConstants(*Material.GetEditorOnlyData(), [&Constants, &Error](const TCHAR* Name, const auto& Input)
	{
		if (Input.UseConstant)
		{
			TSharedPtr<FJsonValue> Value = WriteConstant(Input.Constant);
			if (!Value)
			{
				Error = FString::Printf(TEXT("Invalid constant for material output '%s'."), Name);
				return false;
			}
			Constants->SetField(Name, Value);
		}
		return true;
	});
	if (!bValidConstants)
	{
		return false;
	}

	TSharedRef<FJsonObject> Document = MakeShared<FJsonObject>();
	Document->SetStringField(TEXT("format"), TEXT("MaterialCodec"));
	Document->SetNumberField(TEXT("version"), SchemaVersion);
	Document->SetStringField(TEXT("name"), Material.GetName());
	const TSharedPtr<FJsonObject> Settings = WriteProperties(Material, Error);
	if (!Settings)
	{
		return false;
	}
	Document->SetObjectField(TEXT("settings"), Settings);
	Document->SetArrayField(TEXT("nodes"), MoveTemp(JsonNodes));
	Document->SetObjectField(TEXT("outputs"), Roots);
	Document->SetObjectField(TEXT("constants"), Constants);
	const TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Json);
	const bool bWritten = FJsonSerializer::Serialize(Document, Writer);
	if (!bWritten || FTCHARToUTF8(*Json).Length() > MaxDocumentBytes)
	{
		Json.Reset();
		Error = TEXT("The material could not be serialized within the JSON size limit.");
		return false;
	}
	return true;
}

UMaterial* Decode(const FString& Json, FString& Error)
{
	Error.Reset();
	if (Json.Len() > MaxDocumentBytes || FTCHARToUTF8(*Json).Length() > MaxDocumentBytes)
	{
		Error = TEXT("The JSON document is larger than 16 MiB.");
		return nullptr;
	}
	TSharedPtr<FJsonObject> Document;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Document) || !Document)
	{
		Error = TEXT("Invalid JSON. ") + Reader->GetErrorMessage();
		return nullptr;
	}

	FString Format;
	int32 Version;
	const TSharedPtr<FJsonObject>* Settings = nullptr;
	const TSharedPtr<FJsonObject>* Roots = nullptr;
	const TArray<TSharedPtr<FJsonValue>>* JsonNodes = nullptr;
	if (!Document->TryGetStringField(TEXT("format"), Format) || Format != TEXT("MaterialCodec")
		|| !ReadInt(Document->TryGetField(TEXT("version")), Version) || Version != SchemaVersion
		|| !Document->TryGetObjectField(TEXT("settings"), Settings) || !Document->TryGetObjectField(TEXT("outputs"), Roots)
		|| !Document->TryGetArrayField(TEXT("nodes"), JsonNodes) || JsonNodes->Num() > MaxNodes)
	{
		Error = TEXT("Expected a MaterialCodec version 1 document with settings, outputs and at most 4096 nodes.");
		return nullptr;
	}
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	if (!ReadProperties(*Material, **Settings, Error))
	{
		Error = TEXT("Material settings: ") + Error;
		return nullptr;
	}
	if (Material->NumCustomizedUVs < 0 || Material->NumCustomizedUVs > MP_NumCustomizedUVs)
	{
		Error = TEXT("NumCustomizedUVs must be between 0 and 8.");
		return nullptr;
	}

	TArray<FNode> Nodes;
	FNodeIndices Indices;
	for (const TSharedPtr<FJsonValue>& Value : *JsonNodes)
	{
		const TSharedPtr<FJsonObject>* NodeJson = nullptr;
		const TSharedPtr<FJsonObject>* Properties = nullptr;
		FString Id;
		FString Type;
		int32 X = 0;
		int32 Y = 0;
		if (!Value->TryGetObject(NodeJson) || !(*NodeJson)->TryGetStringField(TEXT("id"), Id)
			|| Id.IsEmpty() || Id.Len() > MaxIdLength || Indices.Contains(Id)
			|| !(*NodeJson)->TryGetStringField(TEXT("type"), Type)
			|| !ReadInt((*NodeJson)->TryGetField(TEXT("x")), X) || !ReadInt((*NodeJson)->TryGetField(TEXT("y")), Y)
			|| !(*NodeJson)->TryGetObjectField(TEXT("properties"), Properties))
		{
			Error = FString::Printf(TEXT("Invalid or duplicate node at array index %d."), Nodes.Num());
			return nullptr;
		}
		UClass* Class = FindNodeClass(Type);
		if (!Class || !Class->GetDefaultObject<UMaterialExpression>()->IsAllowedIn(Material.Get()))
		{
			Error = FString::Printf(TEXT("Unsupported type '%s' for node '%s'."), *Type, *Id);
			return nullptr;
		}
		UMaterialExpression* Expression = UMaterialEditingLibrary::CreateMaterialExpressionEx(
			Material.Get(), nullptr, Class, nullptr, X, Y, false);
		if (!ReadProperties(*Expression, **Properties, Error))
		{
			Error = FString::Printf(TEXT("Node '%s': %s"), *Id, *Error);
			return nullptr;
		}
		if (UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Expression))
		{
			UMaterialFunctionInterface* Function = Call->MaterialFunction;
			Call->MaterialFunction = nullptr;
			if (!Function || !Call->SetMaterialFunction(Function))
			{
				Error = FString::Printf(TEXT("Node '%s' needs an existing material function."), *Id);
				return nullptr;
			}
		}
		if (!CheckPinNames(**NodeJson, TEXT("inputNames"), DescribePins(*Expression, true))
			|| !CheckPinNames(**NodeJson, TEXT("outputNames"), DescribePins(*Expression, false)))
		{
			Error = FString::Printf(TEXT("Pin signature has changed for node '%s'."), *Id);
			return nullptr;
		}
		FGuid Guid;
		if (FGuid::Parse(Id, Guid) && Guid.IsValid())
		{
			Expression->MaterialExpressionGuid = Guid;
		}
		Indices.Add(Id, Nodes.Num());
		FNode& Node = Nodes.AddDefaulted_GetRef();
		Node.Id = MoveTemp(Id);
		Node.Expression = Expression;
		Node.Json = *NodeJson;
	}

	for (int32 Index = 0; Index < Nodes.Num(); ++Index)
	{
		FNode& Node = Nodes[Index];
		const TArray<TSharedPtr<FJsonValue>>* Links = nullptr;
		const int32 InputCount = DescribePins(*Node.Expression, true).Num();
		if (!Node.Json->TryGetArrayField(TEXT("links"), Links) || Links->Num() > InputCount)
		{
			Error = FString::Printf(TEXT("Invalid links array for node '%s'."), *Node.Id);
			return nullptr;
		}
		TSet<int32> Connected;
		for (const TSharedPtr<FJsonValue>& Value : *Links)
		{
			const TSharedPtr<FJsonObject>* Link = nullptr;
			int32 Pin;
			FExpressionInput* Input = nullptr;
			if (!Value->TryGetObject(Link) || !ReadInt((*Link)->TryGetField(TEXT("input")), Pin)
				|| Pin < 0 || Pin >= InputCount || Connected.Contains(Pin) || !(Input = Node.Expression->GetInput(Pin))
				|| !ReadLink(**Link, *Input, Indices, Nodes, Index))
			{
				Error = FString::Printf(TEXT("Invalid or duplicate input connection on node '%s'."), *Node.Id);
				return nullptr;
			}
			Connected.Add(Pin);
		}
	}
	if (!IsAcyclic(Nodes))
	{
		Error = TEXT("The material graph contains a cycle.");
		return nullptr;
	}

	const UEnum* MaterialProperties = StaticEnum<EMaterialProperty>();
	for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : (*Roots)->Values)
	{
		const int64 Property = MaterialProperties->GetValueByNameString(Field.Key);
		FExpressionInput* Input = Property >= 0 && Property < MP_MAX
			? Material->GetExpressionInputForProperty(static_cast<EMaterialProperty>(Property)) : nullptr;
		const TSharedPtr<FJsonObject>* Link = nullptr;
		if (!Input || Input->IsConnected() || !Field.Value->TryGetObject(Link) || !ReadLink(**Link, *Input, Indices, Nodes, INDEX_NONE))
		{
			Error = FString::Printf(TEXT("Invalid material output '%s'."), *Field.Key);
			return nullptr;
		}
	}

	if (Document->HasField(TEXT("constants")))
	{
		const TSharedPtr<FJsonObject>* Constants = nullptr;
		int32 Count = 0;
		if (!Document->TryGetObjectField(TEXT("constants"), Constants)
			|| !VisitConstants(*Material->GetEditorOnlyData(), [Constants, &Count](const TCHAR* Name, auto& Input)
			{
				if (TSharedPtr<FJsonValue> Value = (*Constants)->TryGetField(Name))
				{
					++Count;
					Input.UseConstant = true;
					return ReadConstant(Value, Input.Constant);
				}
				return true;
			}) || Count != (*Constants)->Values.Num())
		{
			Error = TEXT("Invalid material output constant.");
			return nullptr;
		}
	}
	return Material.Get();
}

UMaterial* CreateAsset(UMaterial& Decoded, const FString& ObjectPath, FString& Error)
{
	Error.Reset();
	const FString PackageName = FPackageName::ObjectPathToPackageName(ObjectPath);
	const FString AssetName = FPackageName::ObjectPathToObjectName(ObjectPath);
	if (!FPackageName::IsValidObjectPath(ObjectPath) || !FPackageName::IsValidLongPackageName(PackageName)
		|| FPackageName::GetShortName(PackageName) != AssetName || ObjectPath != PackageName + TEXT(".") + AssetName)
	{
		Error = TEXT("Choose a valid new material asset path.");
		return nullptr;
	}
	if (FindPackage(nullptr, *PackageName) || FPackageName::DoesPackageExist(PackageName))
	{
		Error = FString::Printf(TEXT("A package already exists at '%s'."), *PackageName);
		return nullptr;
	}
	UPackage* Package = CreatePackage(*PackageName);
	UMaterial* Material = CastChecked<UMaterial>(
		StaticDuplicateObject(&Decoded, Package, *AssetName, RF_AllFlags & ~RF_Transient));
	Material->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
	const TArray<FString> Errors = UMaterialEditingLibrary::RecompileMaterial(Material);
	Error = FString::Join(Errors, TEXT("\n"));
	FAssetRegistryModule::AssetCreated(Material);
	Material->MarkPackageDirty();
	return Material;
}
}
