#include "MaterialCodec.h"
#include "MaterialCodecProperties.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionComposite.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionMaterialLayer.h"
#include "Materials/MaterialFunctionMaterialLayerBlend.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/PackageName.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace MaterialCodec
{
namespace
{
	constexpr int32 SchemaVersion = 2;
	constexpr int32 MaxNodes = MaxItems;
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
		TEXT("MaterialFunctionCall"), TEXT("Custom"), TEXT("Composite"), TEXT("PinBase"),
		TEXT("NamedRerouteDeclaration"), TEXT("NamedRerouteUsage"), TEXT("MaterialAttributeLayers"),
		TEXT("FunctionInput"), TEXT("FunctionOutput"), TEXT("CollectionParameter"),
		TEXT("ParticleColor"), TEXT("DecalColor"), TEXT("PerInstanceCustomData"),
		TEXT("EyeAdaptation"), TEXT("EyeAdaptationInverse")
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
		if (!Source || Nodes[*Source].Expression->IsA<UMaterialExpressionComposite>()
			|| Nodes[*Source].Expression->IsA<UMaterialExpressionPinBase>()
			|| !Nodes[*Source].Expression->GetOutputs().IsValidIndex(OutputIndex))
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

	bool SerializeDocument(const TSharedRef<FJsonObject>& Document, FString& Json, FString& Error)
	{
		const TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Json);
		if (!FJsonSerializer::Serialize(Document, Writer) || FTCHARToUTF8(*Json).Length() > MaxDocumentBytes)
		{
			Json.Reset();
			Error = TEXT("The material could not be serialized within the JSON size limit.");
			return false;
		}
		return true;
	}

	UMaterialExpression* ResolveNode(const FJsonObject& Json, const TCHAR* Key, const FNodeIndices& Indices, const TArray<FNode>& Nodes)
	{
		FString Id;
		if (Json.TryGetStringField(Key, Id))
		{
			if (const int32* Index = Indices.Find(Id))
			{
				return Nodes[*Index].Expression;
			}
		}
		return nullptr;
	}

	bool IsVirtualNode(const UMaterialExpression& Expression)
	{
		return Expression.IsA<UMaterialExpressionComposite>() || Expression.IsA<UMaterialExpressionPinBase>();
	}

	const TMap<FString, UClass*>& FunctionTypes()
	{
		static const TMap<FString, UClass*> Types {
			{ TEXT("Function"), UMaterialFunction::StaticClass() },
			{ TEXT("Layer"), UMaterialFunctionMaterialLayer::StaticClass() },
			{ TEXT("LayerBlend"), UMaterialFunctionMaterialLayerBlend::StaticClass() }
		};
		return Types;
	}

	bool RestoreFunctionPin(const FJsonObject& Json, FGuid& Id, TSet<FGuid>& Ids, FName Name, TSet<FName>& Names)
	{
		if (Json.HasField(TEXT("pinId")))
		{
			FString Text;
			if (!Json.TryGetStringField(TEXT("pinId"), Text) || !FGuid::Parse(Text, Id) || !Id.IsValid())
			{
				return false;
			}
		}
		if (!Id.IsValid() || Ids.Contains(Id) || Name.IsNone() || Names.Contains(Name))
		{
			return false;
		}
		Ids.Add(Id);
		Names.Add(Name);
		return true;
	}

	bool WriteStructure(UMaterialExpression& Expression, const FNodeIds& Ids, FJsonObject& Json)
	{
		if (Expression.SubgraphExpression)
		{
			const FString* Parent = Ids.Find(Expression.SubgraphExpression);
			if (!Parent || !Expression.SubgraphExpression->IsA<UMaterialExpressionComposite>())
			{
				return false;
			}
			Json.SetStringField(TEXT("subgraph"), *Parent);
		}
		if (const UMaterialExpressionComposite* Composite = Cast<UMaterialExpressionComposite>(&Expression))
		{
			const FString* Input = Ids.Find(Composite->InputExpressions);
			const FString* Output = Ids.Find(Composite->OutputExpressions);
			if (!Input || !Output)
			{
				return false;
			}
			Json.SetStringField(TEXT("inputBase"), *Input);
			Json.SetStringField(TEXT("outputBase"), *Output);
		}
		if (const UMaterialExpressionPinBase* Base = Cast<UMaterialExpressionPinBase>(&Expression))
		{
			TArray<TSharedPtr<FJsonValue>> Pins;
			for (const FCompositeReroute& Pin : Base->ReroutePins)
			{
				const FString* Id = Ids.Find(Pin.Expression);
				if (!Id)
				{
					return false;
				}
				TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
				Item->SetStringField(TEXT("name"), PinName(Pin.Name));
				Item->SetStringField(TEXT("node"), *Id);
				Pins.Add(MakeShared<FJsonValueObject>(Item));
			}
			Json.SetArrayField(TEXT("ports"), MoveTemp(Pins));
		}
		if (const UMaterialExpressionNamedRerouteUsage* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(&Expression))
		{
			const FString* Declaration = Ids.Find(Usage->Declaration);
			if (!Declaration)
			{
				return false;
			}
			Json.SetStringField(TEXT("declaration"), *Declaration);
		}
		if (const UMaterialExpressionFunctionInput* Input = Cast<UMaterialExpressionFunctionInput>(&Expression))
		{
			Json.SetStringField(TEXT("pinId"), Input->Id.ToString(EGuidFormats::DigitsWithHyphensLower));
		}
		if (const UMaterialExpressionFunctionOutput* Output = Cast<UMaterialExpressionFunctionOutput>(&Expression))
		{
			Json.SetStringField(TEXT("pinId"), Output->Id.ToString(EGuidFormats::DigitsWithHyphensLower));
			Json.SetBoolField(TEXT("lastPreviewed"), Output->bLastPreviewed != 0);
		}
		return true;
	}

	bool ReadParent(UMaterialExpression& Expression, const FJsonObject& Json, const FNodeIndices& Indices, const TArray<FNode>& Nodes)
	{
		if (!Json.HasField(TEXT("subgraph")))
		{
			return true;
		}
		Expression.SubgraphExpression = Cast<UMaterialExpressionComposite>(ResolveNode(Json, TEXT("subgraph"), Indices, Nodes));
		return Expression.SubgraphExpression != nullptr;
	}

	bool ReadStructure(TArray<FNode>& Nodes, const FNodeIndices& Indices, FString& Error)
	{
		TSet<const UMaterialExpression*> AssignedBases;
		TSet<const UMaterialExpression*> AssignedPorts;
		for (FNode& Node : Nodes)
		{
			if (!ReadParent(*Node.Expression, *Node.Json, Indices, Nodes))
			{
				Error = FString::Printf(TEXT("Invalid subgraph for '%s'."), *Node.Id);
				return false;
			}
		}
		for (FNode& Node : Nodes)
		{
			if (UMaterialExpressionComposite* Composite = Cast<UMaterialExpressionComposite>(Node.Expression))
			{
				UMaterialExpressionPinBase* Input = Cast<UMaterialExpressionPinBase>(ResolveNode(*Node.Json, TEXT("inputBase"), Indices, Nodes));
				UMaterialExpressionPinBase* Output = Cast<UMaterialExpressionPinBase>(ResolveNode(*Node.Json, TEXT("outputBase"), Indices, Nodes));
				if (!Input || !Output || Input == Output || Input->SubgraphExpression != Composite || Output->SubgraphExpression != Composite
					|| AssignedBases.Contains(Input) || AssignedBases.Contains(Output))
				{
					Error = FString::Printf(TEXT("Invalid pin bases for subgraph '%s'."), *Node.Id);
					return false;
				}
				Composite->InputExpressions = Input;
				Composite->OutputExpressions = Output;
				Input->PinDirection = EGPD_Output;
				Output->PinDirection = EGPD_Input;
				AssignedBases.Add(Input);
				AssignedBases.Add(Output);
			}
		}
		for (int32 Index = 0; Index < Nodes.Num(); ++Index)
		{
			FNode& Node = Nodes[Index];
			TSet<const UMaterialExpression*> Ancestors;
			for (UMaterialExpression* Owner = Node.Expression; Owner; Owner = Owner->SubgraphExpression)
			{
				if (Ancestors.Contains(Owner))
				{
					Error = FString::Printf(TEXT("Subgraph hierarchy has a cycle at '%s'."), *Node.Id);
					return false;
				}
				Ancestors.Add(Owner);
			}
			if (UMaterialExpressionPinBase* Base = Cast<UMaterialExpressionPinBase>(Node.Expression))
			{
				const TArray<TSharedPtr<FJsonValue>>* Ports = nullptr;
				if (!AssignedBases.Contains(Base) || !Node.Json->TryGetArrayField(TEXT("ports"), Ports) || Ports->Num() > MaxNodes)
				{
					Error = FString::Printf(TEXT("Invalid ports for pin base '%s'."), *Node.Id);
					return false;
				}
				for (const TSharedPtr<FJsonValue>& Port : *Ports)
				{
					const TSharedPtr<FJsonObject>* Item = nullptr;
					FString Name;
					UMaterialExpressionReroute* Reroute = nullptr;
					if (Port->TryGetObject(Item) && (*Item)->TryGetStringField(TEXT("name"), Name) && Name.Len() < NAME_SIZE)
					{
						Reroute = Cast<UMaterialExpressionReroute>(ResolveNode(**Item, TEXT("node"), Indices, Nodes));
					}
					if (!Reroute || Reroute->SubgraphExpression != Base->SubgraphExpression || AssignedPorts.Contains(Reroute))
					{
						Error = FString::Printf(TEXT("Invalid gateway reroute for pin base '%s'."), *Node.Id);
						return false;
					}
					AssignedPorts.Add(Reroute);
					Base->ReroutePins.Emplace(FName(*Name), Reroute);
				}
				Base->Modify(false);
			}
			if (UMaterialExpressionNamedRerouteUsage* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(Node.Expression))
			{
				FString DeclarationId;
				Node.Json->TryGetStringField(TEXT("declaration"), DeclarationId);
				const int32* DeclarationIndex = Indices.Find(DeclarationId);
				UMaterialExpressionNamedRerouteDeclaration* Declaration = DeclarationIndex
					? Cast<UMaterialExpressionNamedRerouteDeclaration>(Nodes[*DeclarationIndex].Expression) : nullptr;
				if (!Declaration)
				{
					Error = FString::Printf(TEXT("Invalid named reroute declaration for '%s'."), *Node.Id);
					return false;
				}
				Usage->SetDeclaration(Declaration);
				++Node.Incoming;
				Nodes[*DeclarationIndex].Dependents.Add(Index);
			}
		}
		for (const FNode& Node : Nodes)
		{
			if (IsVirtualNode(*Node.Expression))
			{
				Node.Expression->GetOutputs();
			}
		}
		return true;
	}

	bool IsLayerStackValid(const FMaterialLayersFunctionsRuntimeData& Layers, const FMaterialLayersFunctionsEditorOnlyData& EditorData)
	{
		const int32 Count = Layers.Layers.Num();
		if (Count == 0)
		{
			return Layers.Blends.IsEmpty();
		}
		return Layers.Blends.Num() == Count - 1 && EditorData.LayerStates.Num() == Count
			&& EditorData.LayerNames.Num() == Count && EditorData.LayerGuids.Num() == Count
			&& EditorData.LayerLinkStates.Num() == Count;
	}

	UMaterialInstanceConstant* ReadInstance(const FJsonObject& Document, FString& Error)
	{
		const TSharedPtr<FJsonObject>* Settings = nullptr;
		const TSharedPtr<FJsonObject>* StaticJson = nullptr;
		if (!Document.TryGetObjectField(TEXT("settings"), Settings)
			|| !Document.TryGetObjectField(TEXT("staticParameters"), StaticJson))
		{
			Error = TEXT("Material Instances require settings and staticParameters.");
			return nullptr;
		}
		TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
		FStaticParameterSet StaticParameters;
		if (!ReadProperties(*Instance, **Settings, Error))
		{
			return nullptr;
		}
		if (!ReadComponents(FStaticParameterSetRuntimeData::StaticStruct(), &StaticParameters.GetRuntime(), (*StaticJson)->TryGetField(TEXT("runtime")))
			|| !ReadComponents(FStaticParameterSetEditorOnlyData::StaticStruct(), &StaticParameters.EditorOnly, (*StaticJson)->TryGetField(TEXT("editor"))))
		{
			Error = TEXT("Invalid staticParameters fields.");
			return nullptr;
		}
		if (!IsLayerStackValid(StaticParameters.MaterialLayers, StaticParameters.EditorOnly.MaterialLayers))
		{
			Error = TEXT("The static Material Layers stack has inconsistent layer and blend counts.");
			return nullptr;
		}
		UMaterialInterface* Parent = Instance->Parent;
		if (!Parent)
		{
			Error = TEXT("Material Instances require an existing parent asset in settings.Parent.");
			return nullptr;
		}
		Instance->Parent = nullptr;
		Instance->SetParentEditorOnly(Parent, false);
		Instance->SetPermutationParameters(StaticParameters, Instance->BasePropertyOverrides);
		return Instance.Get();
	}
}

bool Export(UObject& Asset, FString& Json, FString& Error, const FString* DocumentName)
{
	Json.Reset();
	Error.Reset();
	TSharedRef<FJsonObject> Document = MakeShared<FJsonObject>();
	Document->SetStringField(TEXT("format"), TEXT("MaterialCodec"));
	Document->SetNumberField(TEXT("version"), SchemaVersion);
	Document->SetStringField(TEXT("name"), DocumentName ? *DocumentName : Asset.GetName());
	const TSharedPtr<FJsonObject> Settings = WriteProperties(Asset, Error);
	if (!Settings)
	{
		return false;
	}
	Document->SetObjectField(TEXT("settings"), Settings);
	if (const UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(&Asset))
	{
		const FStaticParameterSet Parameters = Instance->GetStaticParameters();
		const TSharedPtr<FJsonValue> Runtime = WriteComponents(FStaticParameterSetRuntimeData::StaticStruct(), &Parameters.GetRuntime());
		const TSharedPtr<FJsonValue> Editor = WriteComponents(FStaticParameterSetEditorOnlyData::StaticStruct(), &Parameters.EditorOnly);
		if (!Instance->Parent || !Runtime || !Editor)
		{
			Error = TEXT("The Material Instance needs an existing parent and encodable static parameters.");
			return false;
		}
		Document->SetStringField(TEXT("kind"), TEXT("MaterialInstance"));
		TSharedRef<FJsonObject> StaticParameters = MakeShared<FJsonObject>();
		StaticParameters->SetField(TEXT("runtime"), Runtime);
		StaticParameters->SetField(TEXT("editor"), Editor);
		Document->SetObjectField(TEXT("staticParameters"), StaticParameters);
		return SerializeDocument(Document, Json, Error);
	}
	UMaterial* BaseMaterial = Cast<UMaterial>(&Asset);
	UMaterialFunction* Function = Cast<UMaterialFunction>(&Asset);
	const FString* FunctionType = Function ? FunctionTypes().FindKey(Function->GetClass()) : nullptr;
	if (!BaseMaterial && !FunctionType)
	{
		Error = TEXT("Select a Material, Material Instance Constant or supported Material Function asset.");
		return false;
	}
	Document->SetStringField(TEXT("kind"), FunctionType ? TEXT("MaterialFunction") : TEXT("Material"));
	if (FunctionType)
	{
		Document->SetStringField(TEXT("functionType"), *FunctionType);
	}
	const TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions = BaseMaterial ? BaseMaterial->GetExpressions() : Function->GetExpressions();
	const TConstArrayView<TObjectPtr<UMaterialExpressionComment>> EditorComments = BaseMaterial ? BaseMaterial->GetEditorComments() : Function->GetEditorComments();
	const FMaterialExpressionCollection& Collection = BaseMaterial ? BaseMaterial->GetExpressionCollection() : Function->GetExpressionCollection();
	if (Expressions.Num() > MaxNodes)
	{
		Error = TEXT("The material has too many nodes.");
		return false;
	}
	if (EditorComments.Num() > MaxNodes)
	{
		Error = FString::Printf(TEXT("The material has %d comments. At most %d can be exported."), EditorComments.Num(), MaxNodes);
		return false;
	}
	if (Collection.ExpressionExecBegin || Collection.ExpressionExecEnd)
	{
		Error = TEXT("Execution wires are unsupported.");
		return false;
	}

	FNodeIds Ids;
	TSet<FString> UsedIds;
	TArray<FString> Unsupported;
	for (UMaterialExpression* Expression : Expressions)
	{
		if (!Expression)
		{
			continue;
		}
		FString Type = Expression->GetClass()->GetName();
		Type.RemoveFromStart(TEXT("MaterialExpression"));
		if (FindNodeClass(Type) != Expression->GetClass())
		{
			Unsupported.Add(FString::Printf(TEXT("%s at (%d, %d)"), *Type,
				Expression->MaterialExpressionEditorX, Expression->MaterialExpressionEditorY));
			continue;
		}
		FString Id = Expression->GetMaterialExpressionId().ToString(EGuidFormats::DigitsWithHyphensLower);
		if (!Expression->GetMaterialExpressionId().IsValid() || UsedIds.Contains(Id))
		{
			Id = FString::Printf(TEXT("node-%d"), Ids.Num() + 1);
		}
		Ids.Add(Expression, Id);
		UsedIds.Add(Id);
		if (IsVirtualNode(*Expression))
		{
			Expression->GetOutputs();
		}
	}
	if (!Unsupported.IsEmpty())
	{
		Error = TEXT("Unsupported nodes: ") + FString::Join(Unsupported, TEXT(", "));
		return false;
	}

	TArray<TSharedPtr<FJsonValue>> JsonNodes;
	for (UMaterialExpression* Expression : Expressions)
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
		if (!WriteStructure(*Expression, Ids, *Node))
		{
			Error = FString::Printf(TEXT("Invalid graph structure for node '%s'."), *Id);
			return false;
		}
		Node->SetArrayField(TEXT("inputNames"), DescribePins(*Expression, true));
		Node->SetArrayField(TEXT("outputNames"), DescribePins(*Expression, false));

		TArray<TSharedPtr<FJsonValue>> Links;
		for (int32 Index = 0; const FExpressionInput* Input = IsVirtualNode(*Expression) ? nullptr : Expression->GetInput(Index); ++Index)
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

	if (BaseMaterial)
	{
		TSharedRef<FJsonObject> Roots = MakeShared<FJsonObject>();
		const UEnum* OutputProperties = StaticEnum<EMaterialProperty>();
		for (int32 Index = 0; Index < MP_MAX; ++Index)
		{
			const FExpressionInput* Input = BaseMaterial->GetExpressionInputForProperty(static_cast<EMaterialProperty>(Index));
			if (!Input || !Input->IsConnected())
			{
				continue;
			}
			const FString Name = OutputProperties->GetNameStringByValue(Index);
			TSharedPtr<FJsonObject> Link = WriteLink(*Input, Ids);
			if (!Link)
			{
				Error = FString::Printf(TEXT("Invalid source for material output '%s'."), *Name);
				return false;
			}
			Roots->SetObjectField(Name, Link);
		}

		TSharedRef<FJsonObject> Constants = MakeShared<FJsonObject>();
		const bool bValidConstants = VisitConstants(*BaseMaterial->GetEditorOnlyData(), [&Constants, &Error](const TCHAR* Name, const auto& Input)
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
		Document->SetObjectField(TEXT("outputs"), Roots);
		Document->SetObjectField(TEXT("constants"), Constants);
	}

	TArray<TSharedPtr<FJsonValue>> Comments;
	for (UMaterialExpressionComment* Comment : EditorComments)
	{
		if (!Comment)
		{
			continue;
		}
		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		const TSharedPtr<FJsonObject> Properties = WriteProperties(*Comment, Error);
		if (!Properties || !WriteStructure(*Comment, Ids, *Item))
		{
			Error = TEXT("Invalid graph comment or comment ownership.");
			return false;
		}
		Item->SetNumberField(TEXT("x"), Comment->MaterialExpressionEditorX);
		Item->SetNumberField(TEXT("y"), Comment->MaterialExpressionEditorY);
		Item->SetNumberField(TEXT("width"), Comment->SizeX);
		Item->SetNumberField(TEXT("height"), Comment->SizeY);
		if (Comment->GetMaterialExpressionId().IsValid())
		{
			Item->SetStringField(TEXT("id"), Comment->GetMaterialExpressionId().ToString(EGuidFormats::DigitsWithHyphensLower));
		}
		Item->SetObjectField(TEXT("properties"), Properties);
		Comments.Add(MakeShared<FJsonValueObject>(Item));
	}
	const TSharedPtr<FJsonObject> EditorSettings = WriteProperties(BaseMaterial ? static_cast<UObject&>(*BaseMaterial->GetEditorOnlyData()) : *Function->GetEditorOnlyData(), Error);
	if (!EditorSettings)
	{
		return false;
	}
	Document->SetObjectField(TEXT("editorSettings"), EditorSettings);
	Document->SetArrayField(TEXT("comments"), MoveTemp(Comments));
	Document->SetArrayField(TEXT("nodes"), MoveTemp(JsonNodes));
	return SerializeDocument(Document, Json, Error);
}

UObject* Decode(const FString& Json, FString& Error)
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
	int32 Version = 0;
	if (!Document->TryGetStringField(TEXT("format"), Format) || Format != TEXT("MaterialCodec")
		|| !ReadInt(Document->TryGetField(TEXT("version")), Version) || (Version != 1 && Version != SchemaVersion))
	{
		Error = TEXT("Expected a MaterialCodec version 1 or 2 document.");
		return nullptr;
	}
	UClass* AssetClass = UMaterial::StaticClass();
	if (Version == SchemaVersion)
	{
		FString Kind;
		Document->TryGetStringField(TEXT("kind"), Kind);
		if (Kind == TEXT("MaterialInstance"))
		{
			return ReadInstance(*Document, Error);
		}
		if (Kind == TEXT("MaterialFunction"))
		{
			FString FunctionType = TEXT("Function");
			Document->TryGetStringField(TEXT("functionType"), FunctionType);
			UClass* const* FunctionClass = FunctionTypes().Find(FunctionType);
			if (!FunctionClass || Document->HasField(TEXT("outputs")) || Document->HasField(TEXT("constants")))
			{
				Error = TEXT("Material Functions use Function, Layer or LayerBlend and FunctionOutput nodes instead of material outputs or constants.");
				return nullptr;
			}
			AssetClass = *FunctionClass;
		}
		else if (Kind != TEXT("Material"))
		{
			Error = TEXT("Expected document kind Material, MaterialInstance or MaterialFunction.");
			return nullptr;
		}
	}
	const TSharedPtr<FJsonObject>* Settings = nullptr;
	const TSharedPtr<FJsonObject>* Roots = nullptr;
	const TArray<TSharedPtr<FJsonValue>>* JsonNodes = nullptr;
	if (!Document->TryGetObjectField(TEXT("settings"), Settings)
		|| (AssetClass == UMaterial::StaticClass() && !Document->TryGetObjectField(TEXT("outputs"), Roots))
		|| !Document->TryGetArrayField(TEXT("nodes"), JsonNodes) || JsonNodes->Num() > MaxNodes)
	{
		Error = TEXT("Expected settings and at most 4096 nodes. Base Materials also require outputs.");
		return nullptr;
	}
	TStrongObjectPtr<UObject> GraphAsset(NewObject<UObject>(GetTransientPackage(), AssetClass, NAME_None, RF_Transient));
	UMaterial* Material = Cast<UMaterial>(GraphAsset.Get());
	UMaterialFunction* Function = Cast<UMaterialFunction>(GraphAsset.Get());
	if (!ReadProperties(*GraphAsset, **Settings, Error))
	{
		Error = TEXT("Material settings: ") + Error;
		return nullptr;
	}
	if (Material && (Material->NumCustomizedUVs < 0 || Material->NumCustomizedUVs > MP_NumCustomizedUVs))
	{
		Error = TEXT("NumCustomizedUVs must be between 0 and 8.");
		return nullptr;
	}
	if (Document->HasField(TEXT("editorSettings")))
	{
		const TSharedPtr<FJsonObject>* EditorSettings = nullptr;
		UObject* EditorData = Material ? static_cast<UObject*>(Material->GetEditorOnlyData()) : Function->GetEditorOnlyData();
		if (!Document->TryGetObjectField(TEXT("editorSettings"), EditorSettings)
			|| !ReadProperties(*EditorData, **EditorSettings, Error))
		{
			Error = TEXT("Invalid editorSettings. ") + Error;
			return nullptr;
		}
	}

	TArray<FNode> Nodes;
	FNodeIndices Indices;
	TSet<FGuid> FunctionPinIds;
	TSet<FName> FunctionInputNames;
	TSet<FName> FunctionOutputNames;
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
		if (!Class || (!Function && (Class == UMaterialExpressionFunctionInput::StaticClass() || Class == UMaterialExpressionFunctionOutput::StaticClass()))
			|| (Class != UMaterialExpressionPinBase::StaticClass() && !Class->GetDefaultObject<UMaterialExpression>()->IsAllowedIn(GraphAsset.Get())))
		{
			Error = FString::Printf(TEXT("Unsupported type '%s' for node '%s'."), *Type, *Id);
			return nullptr;
		}
		UMaterialExpression* Expression = UMaterialEditingLibrary::CreateMaterialExpressionEx(
			Material, Function, Class, nullptr, X, Y, false);
		Expression->Function = Function;
		if (!ReadProperties(*Expression, **Properties, Error))
		{
			Error = FString::Printf(TEXT("Node '%s': %s"), *Id, *Error);
			return nullptr;
		}
		if (UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Expression))
		{
			UMaterialFunctionInterface* ReferencedFunction = Call->MaterialFunction;
			Call->MaterialFunction = nullptr;
			if (!ReferencedFunction || !Call->SetMaterialFunction(ReferencedFunction))
			{
				Error = FString::Printf(TEXT("Node '%s' needs an existing material function."), *Id);
				return nullptr;
			}
		}
		if (UMaterialExpressionFunctionInput* Input = Cast<UMaterialExpressionFunctionInput>(Expression))
		{
			if (!RestoreFunctionPin(**NodeJson, Input->Id, FunctionPinIds, Input->InputName, FunctionInputNames))
			{
				Error = FString::Printf(TEXT("Invalid or duplicate function input pin on node '%s'."), *Id);
				return nullptr;
			}
		}
		if (UMaterialExpressionFunctionOutput* Output = Cast<UMaterialExpressionFunctionOutput>(Expression))
		{
			bool bLastPreviewed = false;
			if (!RestoreFunctionPin(**NodeJson, Output->Id, FunctionPinIds, Output->OutputName, FunctionOutputNames)
				|| ((*NodeJson)->HasField(TEXT("lastPreviewed")) && !(*NodeJson)->TryGetBoolField(TEXT("lastPreviewed"), bLastPreviewed)))
			{
				Error = FString::Printf(TEXT("Invalid or duplicate function output pin on node '%s'."), *Id);
				return nullptr;
			}
			Output->bLastPreviewed = bLastPreviewed;
		}
		if (UMaterialExpressionCustom* Custom = Cast<UMaterialExpressionCustom>(Expression))
		{
			for (const FString& Path : Custom->IncludeFilePaths)
			{
				if (!Path.StartsWith(TEXT("/")) || Path.Contains(TEXT("..")) || Path.Contains(TEXT("\\")))
				{
					Error = FString::Printf(TEXT("Custom node '%s' requires virtual shader include paths."), *Id);
					return nullptr;
				}
			}
			Custom->RebuildOutputs();
		}
		if (const UMaterialExpressionMaterialAttributeLayers* Layers = Cast<UMaterialExpressionMaterialAttributeLayers>(Expression))
		{
			if (!IsLayerStackValid(Layers->DefaultLayers, Layers->DefaultLayers.EditorOnly))
			{
				Error = FString::Printf(TEXT("Invalid Material Layers stack on node '%s'."), *Id);
				return nullptr;
			}
		}
		if (UMaterialExpressionTextureSample* Sample = Cast<UMaterialExpressionTextureSample>(Expression))
		{
			Sample->ApplyChannelNames();
		}
		if (Expression->IsA<UMaterialExpressionVectorParameter>())
		{
			FPropertyChangedEvent Changed(Expression->GetClass()->FindPropertyByName(TEXT("ChannelNames")));
			Expression->PostEditChangeProperty(Changed);
		}
		if (UMaterialExpressionCollectionParameter* Parameter = Cast<UMaterialExpressionCollectionParameter>(Expression))
		{
			if (Parameter->Collection)
			{
				Parameter->ParameterId = Parameter->Collection->GetParameterId(Parameter->ParameterName);
			}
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
	if (!ReadStructure(Nodes, Indices, Error))
	{
		return nullptr;
	}

	for (int32 Index = 0; Index < Nodes.Num(); ++Index)
	{
		FNode& Node = Nodes[Index];
		const TArray<TSharedPtr<FJsonValue>>* Links = nullptr;
		const TArray<TSharedPtr<FJsonValue>> Inputs = DescribePins(*Node.Expression, true);
		if (!CheckPinNames(*Node.Json, TEXT("inputNames"), Inputs)
			|| !CheckPinNames(*Node.Json, TEXT("outputNames"), DescribePins(*Node.Expression, false)))
		{
			Error = FString::Printf(TEXT("Pin signature has changed for node '%s'."), *Node.Id);
			return nullptr;
		}
		const int32 InputCount = IsVirtualNode(*Node.Expression) ? 0 : Inputs.Num();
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
	if (Document->HasField(TEXT("comments")))
	{
		const TArray<TSharedPtr<FJsonValue>>* Comments = nullptr;
		if (!Document->TryGetArrayField(TEXT("comments"), Comments) || Comments->Num() > MaxNodes)
		{
			Error = TEXT("Invalid graph comments array.");
			return nullptr;
		}
		for (const TSharedPtr<FJsonValue>& Item : *Comments)
		{
			const TSharedPtr<FJsonObject>* CommentJson = nullptr;
			const TSharedPtr<FJsonObject>* Properties = nullptr;
			int32 X = 0, Y = 0, Width = 0, Height = 0;
			if (!Item->TryGetObject(CommentJson) || !ReadInt((*CommentJson)->TryGetField(TEXT("x")), X)
				|| !ReadInt((*CommentJson)->TryGetField(TEXT("y")), Y)
				|| !ReadInt((*CommentJson)->TryGetField(TEXT("width")), Width) || Width <= 0
				|| !ReadInt((*CommentJson)->TryGetField(TEXT("height")), Height) || Height <= 0
				|| !(*CommentJson)->TryGetObjectField(TEXT("properties"), Properties))
			{
				Error = TEXT("Invalid graph comment.");
				return nullptr;
			}
			UMaterialExpressionComment* Comment = UMaterialEditingLibrary::AddCommentBox(GraphAsset.Get(), FString(), X, Y, Width, Height);
			if (!Comment || !ReadParent(*Comment, **CommentJson, Indices, Nodes) || !ReadProperties(*Comment, **Properties, Error))
			{
				Error = TEXT("Invalid graph comment. ") + Error;
				return nullptr;
			}
			Comment->bCommentBubbleVisible = Comment->bCommentBubbleVisible_InDetailsPanel;
			if ((*CommentJson)->HasField(TEXT("id")))
			{
				FString Id;
				if (!(*CommentJson)->TryGetStringField(TEXT("id"), Id)
					|| !FGuid::Parse(Id, Comment->MaterialExpressionGuid) || !Comment->MaterialExpressionGuid.IsValid())
				{
					Error = TEXT("Invalid graph comment GUID.");
					return nullptr;
				}
			}
		}
	}

	if (Function)
	{
		return GraphAsset.Get();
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
	return GraphAsset.Get();
}

void CopyOutputConstants(UMaterial& Target, UMaterial& Source)
{
	const UEnum* Properties = StaticEnum<EMaterialProperty>();
	VisitConstants(*Target.GetEditorOnlyData(), [&Source, Properties](const TCHAR* Name, auto& Input)
	{
		using FInput = std::remove_reference_t<decltype(Input)>;
		const EMaterialProperty Property = static_cast<EMaterialProperty>(Properties->GetValueByNameString(Name));
		FMaterialInputDescription Description;
		if (Source.GetExpressionInputDescription(Property, Description) && Description.Input)
		{
			const FInput& SourceInput = *static_cast<const FInput*>(Description.Input);
			Input.UseConstant = SourceInput.UseConstant;
			if (SourceInput.UseConstant)
			{
				Input.Constant = SourceInput.Constant;
			}
		}
		return true;
	});
}

UObject* CreateAsset(UObject& Decoded, const FString& ObjectPath, FString& Error)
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
	UObject* Material = StaticDuplicateObject(&Decoded, Package, *AssetName, RF_AllFlags & ~RF_Transient);
	Material->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
	if (UMaterial* Base = Cast<UMaterial>(Material))
	{
		for (UMaterialExpression* Expression : Base->GetExpressions())
		{
			if (UMaterialExpressionNamedRerouteUsage* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(Expression))
			{
				Usage->SetDeclaration(Usage->Declaration);
			}
		}
		const TArray<FString> Errors = UMaterialEditingLibrary::RecompileMaterial(Base);
		Error = FString::Join(Errors, TEXT("\n"));
	}
	else if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(Material))
	{
		UMaterialEditingLibrary::UpdateMaterialInstance(Instance);
	}
	else if (UMaterialFunction* Function = Cast<UMaterialFunction>(Material))
	{
		Function->bExposeToLibrary = CastChecked<UMaterialFunction>(&Decoded)->bExposeToLibrary;
		for (UMaterialExpression* Expression : Function->GetExpressions())
		{
			if (UMaterialExpressionNamedRerouteUsage* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(Expression))
			{
				Usage->SetDeclaration(Usage->Declaration);
			}
		}
		UMaterialEditingLibrary::UpdateMaterialFunction(Function);
	}
	FAssetRegistryModule::AssetCreated(Material);
	Material->MarkPackageDirty();
	return Material;
}
}
