#include "MaterialCodecUpdate.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "MaterialCodec.h"
#include "MaterialCodecCommandlet.h"

#include "Dom/JsonObject.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	using MaterialCodec::EUpdateMode;

	TSharedPtr<FJsonObject> ReadUpdateDocument(UObject& Asset, FAutomationTestBase& Test)
	{
		FString Json;
		FString Error;
		if (!MaterialCodec::ExportForUpdate(Asset, Json, Error))
		{
			Test.AddError(Error);
			return nullptr;
		}
		TSharedPtr<FJsonObject> Document;
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Document);
		return Document;
	}

	FString WriteUpdateDocument(const TSharedPtr<FJsonObject>& Document)
	{
		FString Json;
		FJsonSerializer::Serialize(Document.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
		return Json;
	}

	template <typename InExpression>
	InExpression* AddUpdateNode(UMaterial* Material, UMaterialFunction* Function = nullptr)
	{
		InExpression* Node = CastChecked<InExpression>(UMaterialEditingLibrary::CreateMaterialExpressionEx(
			Material, Function, InExpression::StaticClass(), nullptr, 0, 0, false));
		Node->Function = Function;
		return Node;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecInPlaceMaterialTest, "MaterialCodec.InPlace.Material",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecInPlaceMaterialTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	Material->SetShadingModel(MSM_Unlit);
	UMaterialExpressionScalarParameter* Scalar = AddUpdateNode<UMaterialExpressionScalarParameter>(Material.Get());
	Scalar->ParameterName = TEXT("Strength");
	Scalar->DefaultValue = 0.25f;
	UMaterialExpressionAdd* Add = AddUpdateNode<UMaterialExpressionAdd>(Material.Get());
	Add->A.Connect(0, Scalar);
	Add->ConstB = 0.25f;
	UMaterialExpressionConstant* Unused = AddUpdateNode<UMaterialExpressionConstant>(Material.Get());
	Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Add);
	Material->UpdateCachedExpressionData();

	TStrongObjectPtr<UMaterialInstanceConstant> Child(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	Child->SetParentEditorOnly(Material.Get(), false);
	Child->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(Scalar->ParameterName), 0.75f);

	const FGuid NodeGuid = Scalar->GetMaterialExpressionId();
	const FGuid ParameterGuid = Scalar->GetParameterExpressionId();
	TestTrue(TEXT("Fixture parameter has a valid ExpressionGUID"), ParameterGuid.IsValid());
	const FString Path = Material->GetPathName();
	const TSharedPtr<FJsonObject> Document = ReadUpdateDocument(*Material, *this);
	if (!TestNotNull(TEXT("Editable export"), Document.Get()))
	{
		return false;
	}
	const FString Original = WriteUpdateDocument(Document);
	MaterialCodec::FAssetChanges Changes;
	FString Error;
	if (!TestTrue(TEXT("Unedited JSON applies as a no-op"),
		MaterialCodec::UpdateAsset(*Material, Original, EUpdateMode::Apply, Changes, Error)))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("The no-op has no reported changes"), Changes.IsEmpty());
	TestEqual(TEXT("Original node pointer after the no-op"), Material->GetExpressions()[0].Get(), static_cast<UMaterialExpression*>(Scalar));
	TestEqual(TEXT("Original link after the no-op"), Add->A.Expression, static_cast<UMaterialExpression*>(Scalar));

	TArray<TSharedPtr<FJsonValue>> Nodes = Document->GetArrayField(TEXT("nodes"));
	Nodes[0]->AsObject()->GetObjectField(TEXT("properties"))->SetNumberField(TEXT("DefaultValue"), 0.5);
	Nodes[1]->AsObject()->SetArrayField(TEXT("links"), {});
	Nodes.RemoveAt(2);
	const TSharedRef<FJsonObject> NewNode = MakeShared<FJsonObject>();
	NewNode->SetStringField(TEXT("id"), TEXT("new-constant"));
	NewNode->SetStringField(TEXT("type"), TEXT("Constant"));
	NewNode->SetNumberField(TEXT("x"), 70);
	NewNode->SetNumberField(TEXT("y"), 40);
	NewNode->SetObjectField(TEXT("properties"), MakeShared<FJsonObject>());
	NewNode->SetArrayField(TEXT("links"), {});
	Nodes.Add(MakeShared<FJsonValueObject>(NewNode));
	Document->SetArrayField(TEXT("nodes"), Nodes);
	Document->GetObjectField(TEXT("settings"))->SetBoolField(TEXT("TwoSided"), true);
	const FString Updated = WriteUpdateDocument(Document);
	TestTrue(TEXT("Preview succeeds"), MaterialCodec::UpdateAsset(*Material, Updated, EUpdateMode::Preview, Changes, Error));
	TestTrue(TEXT("Preview identifies a setting change"), Changes.ToString().Contains(TEXT("Changed setting TwoSided")));
	TestTrue(TEXT("Preview identifies a node addition"), Changes.ToString().Contains(TEXT("Added node")));
	TestTrue(TEXT("Preview identifies a node removal"), Changes.ToString().Contains(TEXT("Removed node")));
	TestTrue(TEXT("Preview identifies a disconnected input"), Changes.ToString().Contains(TEXT("input 0")));
	TestEqual(TEXT("Preview leaves the original default"), Scalar->DefaultValue, 0.25f);
	TestTrue(TEXT("Preview leaves the original connection"), Add->A.IsConnected());
	const FString Preview = Changes.ToString();

	if (!TestTrue(TEXT("Apply with editor undo"), MaterialCodec::UpdateAsset(*Material, Updated, EUpdateMode::ApplyWithUndo, Changes, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Apply and preview describe the same changes"), Changes.ToString(), Preview);
	TestEqual(TEXT("Asset identity"), FindObject<UMaterial>(nullptr, *Path), Material.Get());
	TestEqual(TEXT("Existing node identity"), Material->GetExpressions()[0].Get(), static_cast<UMaterialExpression*>(Scalar));
	TestEqual(TEXT("Node GUID"), Scalar->GetMaterialExpressionId(), NodeGuid);
	TestEqual(TEXT("Parameter GUID"), Scalar->GetParameterExpressionId(), ParameterGuid);
	TestEqual(TEXT("Edited default"), Scalar->DefaultValue, 0.5f);
	TestTrue(TEXT("Edited material setting"), Material->TwoSided != 0);
	TestFalse(TEXT("Removed expression is absent"), Material->GetExpressions().Contains(Unused));
	TestFalse(TEXT("Requested input disconnection"), Add->A.IsConnected());
	TestEqual(TEXT("Preserved material output points into the same graph"), Material->GetEditorOnlyData()->EmissiveColor.Expression,
		static_cast<UMaterialExpression*>(Add));
	TestEqual(TEXT("Child parent identity"), Child->Parent.Get(), static_cast<UMaterialInterface*>(Material.Get()));
	float Override = 0.0f;
	TestTrue(TEXT("Child override still exists"), Child->GetScalarParameterValue(FHashedMaterialParameterInfo(Scalar->ParameterName), Override, true));
	TestEqual(TEXT("Child override still has its original value"), Override, 0.75f);
	TestFalse(TEXT("The original document is stale after apply"),
		MaterialCodec::UpdateAsset(*Material, Original, EUpdateMode::Preview, Changes, Error));
	TestTrue(TEXT("Stale revision error"), Error.Contains(TEXT("changed since export")));

	TestTrue(TEXT("Undo the whole edit in one operation"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo restores the default"), Scalar->DefaultValue, 0.25f);
	TestFalse(TEXT("Undo restores the material setting"), Material->TwoSided != 0);
	TestTrue(TEXT("Undo restores the original node list"), Material->GetExpressions().Contains(Unused));
	TestEqual(TEXT("Undo restores the original link"), Add->A.Expression, static_cast<UMaterialExpression*>(Scalar));
	TestTrue(TEXT("Redo the whole edit in one operation"), GEditor->RedoTransaction());
	TestEqual(TEXT("Redo restores the edited default"), Scalar->DefaultValue, 0.5f);
	TestFalse(TEXT("Redo restores the disconnected input"), Add->A.IsConnected());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecInPlaceRejectTest, "MaterialCodec.InPlace.Reject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecInPlaceRejectTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	Material->SetShadingModel(MSM_Unlit);
	UMaterialExpressionCustom* Custom = AddUpdateNode<UMaterialExpressionCustom>(Material.Get());
	Custom->OutputType = CMOT_Float1;
	Custom->Code = TEXT("return 0.5;");
	Custom->RebuildOutputs();
	Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Custom);
	FString Original;
	FString Error;
	if (!TestTrue(TEXT("Export the fixture"), MaterialCodec::Export(*Material, Original, Error)))
	{
		return false;
	}
	MaterialCodec::FAssetChanges Changes;
	TestFalse(TEXT("Reject malformed JSON"),
		MaterialCodec::UpdateAsset(*Material, TEXT("{invalid JSON"), EUpdateMode::Apply, Changes, Error));
	TestFalse(TEXT("Reject a legacy document without revision metadata"),
		MaterialCodec::UpdateAsset(*Material, Original, EUpdateMode::Apply, Changes, Error));
	const TSharedPtr<FJsonObject> Document = ReadUpdateDocument(*Material, *this);
	if (!TestNotNull(TEXT("Editable export"), Document.Get()))
	{
		return false;
	}
	const TSharedPtr<FJsonObject>& Properties = Document->GetArrayField(TEXT("nodes"))[0]->AsObject()->GetObjectField(TEXT("properties"));
	Properties->SetStringField(TEXT("Code"), TEXT("return MaterialCodecUndefinedShaderValue;"));
	const FString BrokenShader = WriteUpdateDocument(Document);
	TestTrue(TEXT("Invalid shader is still valid graph JSON"),
		MaterialCodec::UpdateAsset(*Material, BrokenShader, EUpdateMode::Preview, Changes, Error));
	TestFalse(TEXT("Reject a shader compile failure"),
		MaterialCodec::UpdateAsset(*Material, BrokenShader, EUpdateMode::Apply, Changes, Error));
	TestTrue(TEXT("Shader failure includes diagnostics"), Error.Contains(TEXT("shader validation"))
		&& Error.Contains(TEXT("MaterialCodecUndefinedShaderValue")));
	FString AfterFailure;
	TestTrue(TEXT("Export after rejection"), MaterialCodec::Export(*Material, AfterFailure, Error));
	TestEqual(TEXT("All rejected edits leave the original graph and settings intact"), AfterFailure, Original);
	TestEqual(TEXT("Original node pointer remains"), Material->GetExpressions()[0].Get(), static_cast<UMaterialExpression*>(Custom));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecInPlaceOtherKindsTest, "MaterialCodec.InPlace.InstanceAndFunction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecInPlaceOtherKindsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Parent(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Public));
	UMaterialExpressionScalarParameter* Scalar = AddUpdateNode<UMaterialExpressionScalarParameter>(Parent.Get());
	Scalar->ParameterName = TEXT("Strength");
	Parent->GetEditorOnlyData()->EmissiveColor.Connect(0, Scalar);
	Parent->UpdateCachedExpressionData();
	TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Public));
	Instance->SetParentEditorOnly(Parent.Get(), false);
	Instance->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(Scalar->ParameterName), 0.25f);
	// The asset-reference decoder requires an asset package even for temporary fixtures.
	UPackage* FixturePackage = CreatePackage(*(TEXT("/Game/MaterialCodecFixture_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	Parent->SetFlags(RF_Standalone);
	Parent->Rename(nullptr, FixturePackage, REN_DontCreateRedirectors | REN_NonTransactional);

	MaterialCodec::FAssetChanges Changes;
	FString Error;
	const TSharedPtr<FJsonObject> InstanceJson = ReadUpdateDocument(*Instance, *this);
	if (!TestNotNull(TEXT("Editable instance export"), InstanceJson.Get()))
	{
		Parent->ClearFlags(RF_Public | RF_Standalone);
		return false;
	}
	InstanceJson->GetObjectField(TEXT("settings"))->GetArrayField(TEXT("ScalarParameterValues"))[0]->AsObject()
		->SetNumberField(TEXT("ParameterValue"), 0.65);
	const bool bUpdatedInstance = MaterialCodec::UpdateAsset(*Instance, WriteUpdateDocument(InstanceJson), EUpdateMode::Apply, Changes, Error);
	Parent->ClearFlags(RF_Public | RF_Standalone);
	FixturePackage->SetDirtyFlag(false);
	if (!TestTrue(TEXT("Apply instance override"), bUpdatedInstance))
	{
		AddError(Error);
		return false;
	}
	float Override = 0.0f;
	TestTrue(TEXT("Edited instance override exists"),
		Instance->GetScalarParameterValue(FHashedMaterialParameterInfo(Scalar->ParameterName), Override, true));
	TestEqual(TEXT("Edited instance override value"), Override, 0.65f);

	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionConstant* Constant = AddUpdateNode<UMaterialExpressionConstant>(nullptr, Function.Get());
	UMaterialExpressionFunctionOutput* Output = AddUpdateNode<UMaterialExpressionFunctionOutput>(nullptr, Function.Get());
	Output->A.Connect(0, Constant);
	Output->OutputName = TEXT("Result");
	const FGuid OutputPin = Output->Id;
	TStrongObjectPtr<UMaterial> Caller(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionMaterialFunctionCall* Call = UMaterialEditingLibrary::CreateMaterialFunctionCall(Caller.Get(), Function.Get());
	if (!TestNotNull(TEXT("Fixture function call"), Call))
	{
		return false;
	}
	const TSharedPtr<FJsonObject> FunctionJson = ReadUpdateDocument(*Function, *this);
	if (!TestNotNull(TEXT("Editable function export"), FunctionJson.Get()))
	{
		return false;
	}
	FunctionJson->GetArrayField(TEXT("nodes"))[0]->AsObject()->GetObjectField(TEXT("properties"))->SetNumberField(TEXT("R"), 0.8);
	if (!TestTrue(TEXT("Apply function graph"), MaterialCodec::UpdateAsset(*Function, WriteUpdateDocument(FunctionJson),
		EUpdateMode::Apply, Changes, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Edited function value"), Constant->R, 0.8f);
	TestEqual(TEXT("Function output pin ID"), Output->Id, OutputPin);
	TestEqual(TEXT("Function output connection"), Output->A.Expression, static_cast<UMaterialExpression*>(Constant));
	TestEqual(TEXT("Function call still points at the same function"), Call->MaterialFunction.Get(),
		static_cast<UMaterialFunctionInterface*>(Function.Get()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecInPlaceCommandletTest, "MaterialCodec.InPlace.Commandlet",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecInPlaceCommandletTest::RunTest(const FString& Parameters)
{
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Mount = TEXT("/MaterialCodecTests") + Id + TEXT("/");
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("MaterialCodecTests") / Id) + TEXT("/");
	const FString AssetName = TEXT("M_Update");
	const FString PackageName = Mount + AssetName;
	const FString AssetPath = PackageName + TEXT(".") + AssetName;
	const FString PackageFile = Directory / (AssetName + TEXT(".uasset"));
	const FString JsonFile = Directory / TEXT("Update.json");
	IFileManager::Get().MakeDirectory(*Directory, true);
	FPackageName::RegisterMountPoint(Mount, Directory);
	UPackage* Package = CreatePackage(*PackageName);
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(Package, *AssetName, RF_Public | RF_Standalone));
	TStrongObjectPtr<UMaterialCodecCommandlet> Commandlet(NewObject<UMaterialCodecCommandlet>());
	const FString Arguments = FString::Printf(TEXT("-Asset=%s -Json=\"%s\""), *AssetPath, *JsonFile);
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	if (TestTrue(TEXT("Save a scratch package"), UPackage::SavePackage(Package, Material.Get(), *PackageFile, SaveArgs))
		&& TestEqual(TEXT("Export through the commandlet"), Commandlet->Main(TEXT("-Mode=Export ") + Arguments), 0))
	{
		FString Json;
		TestTrue(TEXT("Read commandlet export"), FFileHelper::LoadFileToString(Json, *JsonFile));
		TSharedPtr<FJsonObject> Document;
		if (TestTrue(TEXT("Parse commandlet export"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Document)))
		{
			Document->GetObjectField(TEXT("settings"))->SetBoolField(TEXT("TwoSided"), true);
			TestTrue(TEXT("Write edited fixture JSON"), FFileHelper::SaveStringToFile(WriteUpdateDocument(Document), *JsonFile));
			AddExpectedError(TEXT("A package already exists"), EAutomationExpectedErrorFlags::Contains, 1);
			TestEqual(TEXT("Existing assets require the explicit flag"), Commandlet->Main(TEXT("-Mode=Import ") + Arguments), 1);
			TestEqual(TEXT("Dry run exits successfully"), Commandlet->Main(TEXT("-Mode=Import -InPlace -DryRun ") + Arguments), 0);
			TestFalse(TEXT("Dry run leaves the asset untouched"), Material->TwoSided != 0);
			TestEqual(TEXT("In-place import exits successfully"), Commandlet->Main(TEXT("-Mode=Import -InPlace ") + Arguments), 0);
			TestTrue(TEXT("In-place import updates the existing object"), Material->TwoSided != 0);
			TestFalse(TEXT("The changed package was saved"), Package->IsDirty());
			AddExpectedError(TEXT("changed since export"), EAutomationExpectedErrorFlags::Contains, 1);
			TestEqual(TEXT("The pre-save revision is stale"), Commandlet->Main(TEXT("-Mode=Import -InPlace ") + Arguments), 1);
		}
	}
	Material->ClearFlags(RF_Public | RF_Standalone);
	Package->SetDirtyFlag(false);
	FPackageName::UnRegisterMountPoint(Mount, Directory);
	IFileManager::Get().Delete(*JsonFile);
	IFileManager::Get().Delete(*PackageFile);
	IFileManager::Get().DeleteDirectory(*Directory);
	return true;
}

#endif

