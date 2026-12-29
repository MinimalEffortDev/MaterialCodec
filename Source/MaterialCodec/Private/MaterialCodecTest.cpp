#include "MaterialCodec.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Engine/Texture.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecRoundTripTest, "MaterialCodec.RoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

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

	TStrongObjectPtr<UMaterial> Decoded(MaterialCodec::Decode(Text, Error));
	if (!Decoded)
	{
		AddError(Error);
		return false;
	}
	const FString AssetName = TEXT("MaterialCodecTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString UniquePath = TEXT("/Game/") + AssetName + TEXT(".") + AssetName;
	UMaterial* Imported = MaterialCodec::CreateAsset(*Decoded, UniquePath, Error);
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

	Nodes[1]->AsObject()->SetStringField(TEXT("type"), TEXT("Custom"));
	Text.Reset();
	FJsonSerializer::Serialize(Document.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));
	TestNull(TEXT("Unsupported node types are rejected"), MaterialCodec::Decode(Text, Error));
	TestTrue(TEXT("Unsupported type error is reported"), Error.Contains(TEXT("Unsupported type")));
	return true;
}

#endif
