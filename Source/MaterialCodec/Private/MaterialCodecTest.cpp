#include "MaterialCodec.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Engine/Texture.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionComposite.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecContextNodeTest, "MaterialCodec.ContextNodeRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecContextNodeTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	const TCHAR* Classes[] = {
		TEXT("CollectionParameter"), TEXT("ParticleColor"), TEXT("DecalColor"),
		TEXT("PerInstanceCustomData"), TEXT("EyeAdaptation"), TEXT("EyeAdaptationInverse")
	};
	for (const TCHAR* Type : Classes)
	{
		UClass* Class = FindObject<UClass>(nullptr, *(FString(TEXT("/Script/Engine.MaterialExpression")) + Type));
		if (!TestNotNull(Type, Class))
		{
			return false;
		}
		UMaterialEditingLibrary::CreateMaterialExpressionEx(Material.Get(), nullptr, Class, nullptr, 0, 0, false);
	}
	FString Json;
	FString Error;
	if (!MaterialCodec::Export(*Material, Json, Error))
	{
		AddError(Error);
		return false;
	}
	TStrongObjectPtr<UObject> Decoded(MaterialCodec::Decode(Json, Error));
	if (!Decoded)
	{
		AddError(Error);
		return false;
	}
	FString Reexported;
	const FString Name = Material->GetName();
	if (!MaterialCodec::Export(*Decoded, Reexported, Error, &Name))
	{
		AddError(Error);
		return false;
	}
	return TestEqual(TEXT("The context nodes re-export identically"), Reexported, Json);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecLimitsTest, "MaterialCodec.Limits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

/** Whatever is exported can be read again. What is too long for that is refused with its count. */
bool FMaterialCodecLimitsTest::RunTest(const FString& Parameters)
{
	constexpr int32 Most = 4096;
	for (const int32 Count : { Most, Most + 1 })
	{
		const bool bFits = Count <= Most;
		TStrongObjectPtr<UMaterial> WithPaths(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		UMaterialExpressionCustom* Custom = CastChecked<UMaterialExpressionCustom>(UMaterialEditingLibrary::CreateMaterialExpressionEx(
			WithPaths.Get(), nullptr, UMaterialExpressionCustom::StaticClass(), nullptr, 0, 0, false));
		Custom->IncludeFilePaths.Init(TEXT("/Engine/A.ush"), Count);
		TStrongObjectPtr<UMaterial> WithComments(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(WithComments.Get());
			Comment->Material = WithComments.Get();
			Comment->SizeX = 100;
			Comment->SizeY = 100;
			WithComments->GetExpressionCollection().AddComment(Comment);
		}
		for (UMaterial* Material : { WithPaths.Get(), WithComments.Get() })
		{
			FString Json;
			FString Error;
			const bool bExported = MaterialCodec::Export(*Material, Json, Error);
			TestEqual(FString::Printf(TEXT("%d items: %s"), Count, *Error), bExported, bFits);
			TestTrue(TEXT("The count is named"), bFits || Error.Contains(FString::FromInt(Count)));
			if (bExported)
			{
				const TStrongObjectPtr<UObject> Decoded(MaterialCodec::Decode(Json, Error));
				TestTrue(FString::Printf(TEXT("%d items can be read again: %s"), Count, *Error), Decoded.IsValid());
			}
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecRoundTripTest, "MaterialCodec.RoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecRoundTripTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Source(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	Source->TwoSided = true;
	Source->GetEditorOnlyData()->Metallic.UseConstant = true;
	Source->GetEditorOnlyData()->Metallic.Constant = 0.25f;

	UMaterialExpressionScalarParameter* Parameter = CastChecked<UMaterialExpressionScalarParameter>(
		UMaterialEditingLibrary::CreateMaterialExpressionEx(Source.Get(), nullptr,
			UMaterialExpressionScalarParameter::StaticClass(), nullptr, -240, 20, false));
	Parameter->ParameterName = TEXT("Brightness");
	Parameter->DefaultValue = 0.2f;
	UMaterialExpressionAdd* Addition = CastChecked<UMaterialExpressionAdd>(
		UMaterialEditingLibrary::CreateMaterialExpressionEx(Source.Get(), nullptr,
			UMaterialExpressionAdd::StaticClass(), nullptr, 10, 30, false));
	Addition->A.Connect(0, Parameter);
	Addition->ConstB = 0.1f;
	Source->GetExpressionInputForProperty(MP_EmissiveColor)->Connect(0, Addition);
	UTexture* Texture = LoadObject<UTexture>(nullptr, TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture"));
	UMaterialFunctionInterface* Function = LoadObject<UMaterialFunctionInterface>(nullptr,
		TEXT("/Engine/Functions/Engine_MaterialFunctions02/Utility/MakeFloat3.MakeFloat3"));
	if (!TestNotNull(TEXT("Engine texture fixture"), Texture) || !TestNotNull(TEXT("Engine function fixture"), Function))
	{
		return false;
	}
	UMaterialExpressionTextureSample* Sample = CastChecked<UMaterialExpressionTextureSample>(
		UMaterialEditingLibrary::CreateMaterialExpressionEx(Source.Get(), nullptr,
			UMaterialExpressionTextureSample::StaticClass(), Texture, -240, 120, false));
	Source->GetExpressionInputForProperty(MP_BaseColor)->Connect(0, Sample);
	UMaterialExpressionMaterialFunctionCall* Call = UMaterialEditingLibrary::CreateMaterialFunctionCall(Source.Get(), Function);
	if (!TestNotNull(TEXT("Function call fixture"), Call) || !TestNotNull(TEXT("Function call input"), Call->GetInput(0)))
	{
		return false;
	}
	Call->GetInput(0)->Connect(0, Parameter);

	FString Text;
	FString Error;
	if (!MaterialCodec::Export(*Source, Text, Error))
	{
		AddError(Error);
		return false;
	}
	TSharedPtr<FJsonObject> Document;
	if (!TestTrue(TEXT("The export is JSON"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Document))
		|| !Document)
	{
		return false;
	}
	const TArray<TSharedPtr<FJsonValue>>& Nodes = Document->GetArrayField(TEXT("nodes"));
	if (!TestEqual(TEXT("Exported node count"), Nodes.Num(), 4))
	{
		return false;
	}
	Nodes[0]->AsObject()->GetObjectField(TEXT("properties"))->SetNumberField(TEXT("DefaultValue"), 0.8);
	Text.Reset();
	FJsonSerializer::Serialize(Document.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));

	TStrongObjectPtr<UMaterial> Decoded(Cast<UMaterial>(MaterialCodec::Decode(Text, Error)));
	if (!Decoded)
	{
		AddError(Error);
		return false;
	}
	const FString AssetName = TEXT("MaterialCodecTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString UniquePath = TEXT("/Game/") + AssetName + TEXT(".") + AssetName;
	UMaterial* Imported = Cast<UMaterial>(MaterialCodec::CreateAsset(*Decoded, UniquePath, Error));
	if (!TestNotNull(TEXT("The importer creates a new asset"), Imported))
	{
		AddError(Error);
		return false;
	}
	const TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions = Imported->GetExpressions();
	if (!TestEqual(TEXT("Imported node count"), Expressions.Num(), 4))
	{
		return false;
	}
	const UMaterialExpressionScalarParameter* ImportedParameter = CastChecked<UMaterialExpressionScalarParameter>(Expressions[0]);
	const UMaterialExpressionAdd* ImportedAddition = CastChecked<UMaterialExpressionAdd>(Expressions[1]);
	TestEqual(TEXT("Edited parameter"), ImportedParameter->DefaultValue, 0.8f);
	TestEqual(TEXT("Parameter name"), ImportedParameter->ParameterName, FName(TEXT("Brightness")));
	TestEqual(TEXT("Node position"), ImportedParameter->MaterialExpressionEditorX, -240);
	TestTrue(TEXT("Input points at the imported node"), ImportedAddition->A.Expression == ImportedParameter);
	TestTrue(TEXT("Material output is connected"), Imported->GetExpressionInputForProperty(MP_EmissiveColor)->Expression == ImportedAddition);
	const UMaterialExpressionTextureSample* ImportedSample = CastChecked<UMaterialExpressionTextureSample>(Expressions[2]);
	UMaterialExpressionMaterialFunctionCall* ImportedCall = CastChecked<UMaterialExpressionMaterialFunctionCall>(Expressions[3]);
	TestTrue(TEXT("Texture asset reference survives"), ImportedSample->Texture == Texture);
	TestTrue(TEXT("Function asset reference survives"), ImportedCall->MaterialFunction == Function);
	const FExpressionInput* ImportedFunctionInput = ImportedCall->GetInput(0);
	TestTrue(TEXT("Function pins are reconstructed"), ImportedFunctionInput && ImportedFunctionInput->Expression == ImportedParameter);
	TestTrue(TEXT("Material setting was restored"), Imported->TwoSided);
	TestTrue(TEXT("Material constant is enabled"), Imported->GetEditorOnlyData()->Metallic.UseConstant != 0);
	TestEqual(TEXT("Material constant value"), Imported->GetEditorOnlyData()->Metallic.Constant, 0.25f);
	TestNull(TEXT("An existing package cannot be overwritten"), MaterialCodec::CreateAsset(*Decoded, UniquePath, Error));

	const TSharedPtr<FJsonObject> Link = Nodes[1]->AsObject()->GetArrayField(TEXT("links"))[0]->AsObject();
	Link->SetStringField(TEXT("node"), Nodes[1]->AsObject()->GetStringField(TEXT("id")));
	Text.Reset();
	FJsonSerializer::Serialize(Document.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));
	TestNull(TEXT("Cycles are rejected"), MaterialCodec::Decode(Text, Error));
	TestTrue(TEXT("Cycle error is reported"), Error.Contains(TEXT("cycle")));

	Nodes[1]->AsObject()->SetStringField(TEXT("type"), TEXT("UnsupportedTestNode"));
	Text.Reset();
	FJsonSerializer::Serialize(Document.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));
	TestNull(TEXT("Unsupported node types are rejected"), MaterialCodec::Decode(Text, Error));
	TestTrue(TEXT("Unsupported type error is reported"), Error.Contains(TEXT("Unsupported type")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecAdvancedTest, "MaterialCodec.AdvancedRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecAdvancedTest::RunTest(const FString& Parameters)
{
	const FString Graph = TEXT(R"JSON({
		"format":"MaterialCodec", "version":2, "kind":"Material",
		"settings":{"DisplacementScaling":{"Magnitude":7.0,"Center":0.25}},
		"editorSettings":{"ParameterGroupData":[{"GroupName":"Surface","GroupSortPriority":3}]},
		"nodes":[
			{"id":"amount","type":"ScalarParameter","x":-300,"y":0,
				"properties":{"ParameterName":"Strength","DefaultValue":0.5},"links":[]},
			{"id":"group","type":"Composite","x":0,"y":0,"inputBase":"in","outputBase":"out",
				"properties":{"SubgraphName":"Shape"},"links":[]},
			{"id":"in","type":"PinBase","x":-200,"y":0,"subgraph":"group","properties":{},"links":[],
				"ports":[{"name":"Strength","node":"gatewayIn"}]},
			{"id":"out","type":"PinBase","x":200,"y":0,"subgraph":"group","properties":{},"links":[],
				"ports":[{"name":"Value","node":"gatewayOut"}]},
			{"id":"gatewayIn","type":"Reroute","x":-120,"y":0,"subgraph":"group","properties":{},
				"links":[{"input":0,"node":"amount","output":0}]},
			{"id":"code","type":"Custom","x":0,"y":0,"subgraph":"group",
				"properties":{"Code":"return Value * 2.0;","Inputs":[{"InputName":"Value"}],
					"AdditionalDefines":[{"DefineName":"CODEC_TEST","DefineValue":"1"}]},
				"links":[{"input":0,"node":"gatewayIn","output":0}]},
			{"id":"gatewayOut","type":"Reroute","x":100,"y":0,"subgraph":"group","properties":{},
				"links":[{"input":0,"node":"code","output":0}]},
			{"id":"declare","type":"NamedRerouteDeclaration","x":200,"y":0,"properties":{"Name":"Value"},
				"links":[{"input":0,"node":"gatewayOut","output":0}]},
			{"id":"use","type":"NamedRerouteUsage","x":400,"y":0,"declaration":"declare","properties":{},"links":[]}
		],
		"comments":[{"x":-50,"y":-50,"width":300,"height":100,"subgraph":"group",
			"properties":{"Text":"Shader logic","FontSize":22}}],
		"outputs":{"MP_EmissiveColor":{"node":"use","output":0}}
	})JSON");
	FString Error;
	TStrongObjectPtr<UMaterial> First(Cast<UMaterial>(MaterialCodec::Decode(Graph, Error)));
	if (!First)
	{
		AddError(Error);
		return false;
	}
	FString Json;
	if (!MaterialCodec::Export(*First, Json, Error))
	{
		AddError(Error);
		return false;
	}
	TStrongObjectPtr<UMaterial> Decoded(Cast<UMaterial>(MaterialCodec::Decode(Json, Error)));
	if (!Decoded)
	{
		AddError(Error);
		return false;
	}
	const FString AssetName = TEXT("MaterialCodecAdvancedTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString AssetPath = TEXT("/Game/") + AssetName + TEXT(".") + AssetName;
	UMaterial* Material = Cast<UMaterial>(MaterialCodec::CreateAsset(*Decoded, AssetPath, Error));
	if (!TestNotNull(TEXT("Advanced graph is created"), Material))
	{
		AddError(Error);
		return false;
	}
	const TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions = Material->GetExpressions();
	if (!TestEqual(TEXT("Advanced node count"), Expressions.Num(), 9)
		|| !TestEqual(TEXT("Comment count"), Material->GetEditorComments().Num(), 1)
		|| !TestEqual(TEXT("Parameter group count"), Material->GetEditorOnlyData()->ParameterGroupData.Num(), 1))
	{
		return false;
	}
	const UMaterialExpressionComposite* Group = CastChecked<UMaterialExpressionComposite>(Expressions[1]);
	const UMaterialExpressionCustom* Custom = CastChecked<UMaterialExpressionCustom>(Expressions[5]);
	const UMaterialExpressionNamedRerouteUsage* Usage = CastChecked<UMaterialExpressionNamedRerouteUsage>(Expressions[8]);
	TestTrue(TEXT("Custom shader remains within its subgraph"), Custom->SubgraphExpression == Group);
	TestEqual(TEXT("HLSL preserved"), Custom->Code, FString(TEXT("return Value * 2.0;")));
	TestEqual(TEXT("HLSL define preserved"), Custom->AdditionalDefines.Num(), 1);
	TestTrue(TEXT("Subgraph input gateway restored"), Group->InputExpressions->ReroutePins[0].Expression.Get() == Expressions[4].Get());
	TestTrue(TEXT("Named reroute declaration restored"), Usage->Declaration.Get() == Expressions[7].Get());
	TestEqual(TEXT("Named reroute GUID synchronized"), Usage->DeclarationGuid, Usage->Declaration->VariableGuid);
	TestEqual(TEXT("Displacement restored"), Material->DisplacementScaling.Magnitude, 7.0f);
	TestEqual(TEXT("Parameter group restored"), Material->GetEditorOnlyData()->ParameterGroupData[0].GroupSortPriority, 3);
	TestEqual(TEXT("Comment text restored"), Material->GetEditorComments()[0]->Text, FString(TEXT("Shader logic")));
	TestTrue(TEXT("Comment subgraph restored"), Material->GetEditorComments()[0]->SubgraphExpression == Group);

	TStrongObjectPtr<UMaterialInstanceConstant> Source(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	Source->SetParentEditorOnly(Material, false);
	Source->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("Strength")), 0.8f);
	Source->BasePropertyOverrides.bOverride_TwoSided = true;
	Source->BasePropertyOverrides.TwoSided = true;
	FStaticParameterSet Static = Source->GetStaticParameters();
	FStaticSwitchParameter& Switch = Static.StaticSwitchParameters.AddDefaulted_GetRef();
	Switch.ParameterInfo = FMaterialParameterInfo(TEXT("CodecSwitch"));
	Switch.ExpressionGUID = FGuid::NewGuid();
	Switch.bOverride = true;
	Switch.Value = true;
	Source->SetPermutationParameters(Static, Source->BasePropertyOverrides);
	if (!MaterialCodec::Export(*Source, Json, Error))
	{
		AddError(Error);
		return false;
	}
	TStrongObjectPtr<UMaterialInstanceConstant> Instance(Cast<UMaterialInstanceConstant>(MaterialCodec::Decode(Json, Error)));
	if (!Instance || !TestEqual(TEXT("One instance override"), Instance->ScalarParameterValues.Num(), 1))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Instance parent restored"), Instance->Parent == Material);
	TestEqual(TEXT("Scalar override value"), Instance->ScalarParameterValues[0].ParameterValue, 0.8f);
	TestTrue(TEXT("Two-sided override restored"), Instance->BasePropertyOverrides.bOverride_TwoSided && Instance->BasePropertyOverrides.TwoSided);
	const FStaticParameterSet Restored = Instance->GetStaticParameters();
	if (TestEqual(TEXT("One static switch override"), Restored.StaticSwitchParameters.Num(), 1))
	{
		TestEqual(TEXT("Static switch name"), Restored.StaticSwitchParameters[0].ParameterInfo.Name, FName(TEXT("CodecSwitch")));
		TestTrue(TEXT("Static switch value"), Restored.StaticSwitchParameters[0].Value);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecFunctionTest, "MaterialCodec.FunctionRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecFunctionTest::RunTest(const FString& Parameters)
{
	const FString Graph = TEXT(R"JSON({
		"format":"MaterialCodec", "version":2, "kind":"MaterialFunction", "functionType":"Function",
		"settings":{"bExposeToLibrary":true},
		"nodes":[
			{"id":"incoming","type":"FunctionInput","x":-250,"y":0,
				"pinId":"11111111-1111-1111-1111-111111111111",
				"properties":{"InputName":"Strength","InputType":"FunctionInput_Scalar",
					"PreviewValue":{"X":0.7,"Y":0,"Z":0,"W":0},"bUsePreviewValueAsDefault":true},"links":[]},
			{"id":"outgoing","type":"FunctionOutput","x":260,"y":0,
				"pinId":"22222222-2222-2222-2222-222222222222","properties":{"OutputName":"Result"},
				"links":[{"input":0,"node":"incoming","output":0}]}
		]
	})JSON");
	FString Error;
	TStrongObjectPtr<UMaterialFunction> Authored(Cast<UMaterialFunction>(MaterialCodec::Decode(Graph, Error)));
	if (!Authored)
	{
		AddError(Error);
		return false;
	}
	const FString Name = TEXT("MaterialCodecFunctionTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Path = TEXT("/Game/") + Name + TEXT(".") + Name;
	UMaterialFunction* Asset = Cast<UMaterialFunction>(MaterialCodec::CreateAsset(*Authored, Path, Error));
	if (!Asset)
	{
		AddError(Error);
		return false;
	}
	FString Exported;
	if (!MaterialCodec::Export(*Asset, Exported, Error))
	{
		AddError(Error);
		return false;
	}
	TStrongObjectPtr<UMaterialFunction> Restored(Cast<UMaterialFunction>(MaterialCodec::Decode(Exported, Error)));
	if (!Restored || !TestEqual(TEXT("Function node count"), Restored->GetExpressions().Num(), 2))
	{
		AddError(Error);
		return false;
	}
	const UMaterialExpressionFunctionInput* Input = CastChecked<UMaterialExpressionFunctionInput>(Restored->GetExpressions()[0]);
	const UMaterialExpressionFunctionOutput* Output = CastChecked<UMaterialExpressionFunctionOutput>(Restored->GetExpressions()[1]);
	TestTrue(TEXT("Function library setting survives import"), Restored->bExposeToLibrary != 0);
	TestEqual(TEXT("Input pin ID is stable"), Input->Id, FGuid(0x11111111, 0x11111111, 0x11111111, 0x11111111));
	TestEqual(TEXT("Output pin ID is stable"), Output->Id, FGuid(0x22222222, 0x22222222, 0x22222222, 0x22222222));
	TestEqual(TEXT("Scalar input default"), Input->PreviewValue.X, 0.7f);
	TestTrue(TEXT("Function output points to the input node"), Output->A.Expression == Input);

	TStrongObjectPtr<UMaterial> CallingMaterial(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionMaterialFunctionCall* Call = UMaterialEditingLibrary::CreateMaterialFunctionCall(CallingMaterial.Get(), Asset);
	if (TestNotNull(TEXT("The imported function is callable"), Call))
	{
		TestEqual(TEXT("The caller sees the input name"), Call->GetInputNameWithType(0, false), FName(TEXT("Strength")));
		TestEqual(TEXT("The caller sees the output name"), Call->GetOutputs()[0].OutputName, FName(TEXT("Result")));
	}
	return true;
}

#endif
