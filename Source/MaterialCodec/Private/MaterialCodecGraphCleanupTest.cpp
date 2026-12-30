#include "MaterialCodecGraphCleanup.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "HAL/FileManager.h"
#include "MaterialCodecCommandlet.h"
#include "MaterialCodecEditorLibrary.h"
#include "MaterialEditingLibrary.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode.h"
#include "MaterialGraph/MaterialGraphNode_Root.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionParticleColor.h"
#include "Materials/MaterialExpressionDecalColor.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureObjectParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Tests/TestAssetSandbox.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	template<typename T>
	T* MakeExpression(UMaterial& Material, int32 X, int32 Y)
	{
		return CastChecked<T>(UMaterialEditingLibrary::CreateMaterialExpressionEx(&Material, nullptr,
			T::StaticClass(), nullptr, X, Y, false));
	}

	UMaterialGraph* MakeGraph(UMaterial& Material)
	{
		return &MaterialCodec::GraphCleanup::RebuildGraph(Material, nullptr);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecArrangeGraphTest, "MaterialCodec.GraphCleanup.Arrange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecArrangeGraphTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transactional));
	UMaterialExpressionConstant3Vector* Color = MakeExpression<UMaterialExpressionConstant3Vector>(*Material, 390, 500);
	UMaterialExpressionAdd* Add = MakeExpression<UMaterialExpressionAdd>(*Material, 40, 350);
	UMaterialExpressionAdd* Commented = MakeExpression<UMaterialExpressionAdd>(*Material, 120, 100);
	Add->A.Connect(2, Color);
	Material->GetExpressionInputForProperty(MP_BaseColor)->Connect(0, Add);
	Material->EditorX = 1410;
	Material->EditorY = 20;
	UMaterialEditingLibrary::AddCommentBox(Material.Get(), TEXT("Reference"), 0, 0, 500, 300);
	UMaterialGraph* Graph = MakeGraph(*Material);

	const TSet<UEdGraphNode*> OnlyColor{Color->GraphNode};
	const int32 OriginalAddX = Add->MaterialExpressionEditorX;
	TestTrue(TEXT("Arrange moves the selected node"), MaterialCodec::GraphCleanup::Arrange(*Graph, OnlyColor) > 0);
	TestEqual(TEXT("The unselected node stays in place"), Add->MaterialExpressionEditorX, OriginalAddX);

	TestTrue(TEXT("Arrange moves the rest of the root graph"), MaterialCodec::GraphCleanup::Arrange(*Graph, {}) > 0);
	TestTrue(TEXT("Producer is left of consumer"), Color->MaterialExpressionEditorX < Add->MaterialExpressionEditorX);
	TestTrue(TEXT("Consumer is left of material output"), Add->MaterialExpressionEditorX < Material->EditorX);
	TestEqual(TEXT("The output stays anchored"), Material->EditorX, 1410);
	TestEqual(TEXT("The commented node stays inside its box"), Commented->MaterialExpressionEditorX, 120);
	TestEqual(TEXT("The original output channel is unchanged"), Add->A.OutputIndex, 2);
	TestTrue(TEXT("Position reaches the source expression"), Color->GraphNode->NodePosX == Color->MaterialExpressionEditorX);
	TestEqual(TEXT("Arranging again changes no nodes"), MaterialCodec::GraphCleanup::Arrange(*Graph, {}), 0);

	TStrongObjectPtr<UMaterial> FanInMaterial(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transactional));
	UMaterialExpressionCustom* Consumer = MakeExpression<UMaterialExpressionCustom>(*FanInMaterial, 0, 0);
	TArray<UMaterialExpressionScalarParameter*> ParametersByPin;
	for (int32 PinIndex = 0; PinIndex < 9; ++PinIndex)
	{
		UMaterialExpressionScalarParameter* Parameter = MakeExpression<UMaterialExpressionScalarParameter>(
			*FanInMaterial, -900, (8 - PinIndex) * 300);
		Parameter->ParameterName = *FString::Printf(TEXT("Parameter %d"), PinIndex);
		Parameter->bCollapsed = true;
		FCustomInput& Input = PinIndex == 0 ? Consumer->Inputs[0] : Consumer->Inputs.AddDefaulted_GetRef();
		Input.InputName = *FString::Printf(TEXT("Input%d"), PinIndex);
		Input.Input.Connect(0, Parameter);
		ParametersByPin.Add(Parameter);
	}
	FanInMaterial->GetExpressionInputForProperty(MP_BaseColor)->Connect(0, Consumer);
	FanInMaterial->EditorX = 1000;
	UMaterialGraph* FanInGraph = MakeGraph(*FanInMaterial);
	MaterialCodec::GraphCleanup::Arrange(*FanInGraph, {});
	for (int32 PinIndex = 1; PinIndex < ParametersByPin.Num(); ++PinIndex)
	{
		TestTrue(TEXT("Independent parameters follow the consumer pin order"),
			ParametersByPin[PinIndex - 1]->MaterialExpressionEditorY < ParametersByPin[PinIndex]->MaterialExpressionEditorY);
	}
	const int32 Top = ParametersByPin[0]->MaterialExpressionEditorY;
	const int32 Bottom = ParametersByPin.Last()->MaterialExpressionEditorY;
	TestTrue(TEXT("Collapsed parameters occupy a compact column"), Bottom - Top < 1250);
	TestTrue(TEXT("The input bank straddles the consumer"), Top < Consumer->MaterialExpressionEditorY
		&& Bottom > Consumer->MaterialExpressionEditorY);
	TestEqual(TEXT("The compact fan-in layout is stable"), MaterialCodec::GraphCleanup::Arrange(*FanInGraph, {}), 0);

	TStrongObjectPtr<UMaterial> ColorMaterial(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transactional));
	UMaterialExpressionCustom* ColorConsumer = MakeExpression<UMaterialExpressionCustom>(*ColorMaterial, 0, 0);
	UMaterialExpression* ColorInputs[] = {
		MakeExpression<UMaterialExpressionParticleColor>(*ColorMaterial, -900, 0),
		MakeExpression<UMaterialExpressionDecalColor>(*ColorMaterial, -900, 10),
		MakeExpression<UMaterialExpressionVertexColor>(*ColorMaterial, -900, 20),
		MakeExpression<UMaterialExpressionScalarParameter>(*ColorMaterial, -900, 30)
	};
	ColorConsumer->Inputs.SetNum(UE_ARRAY_COUNT(ColorInputs));
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(ColorInputs); ++Index)
	{
		ColorConsumer->Inputs[Index].InputName = *FString::Printf(TEXT("Input%d"), Index);
		ColorConsumer->Inputs[Index].Input.Connect(0, ColorInputs[Index]);
	}
	MaterialCodec::GraphCleanup::Arrange(*MakeGraph(*ColorMaterial), {});
	TestTrue(TEXT("Particle Color leaves room for all six pins"),
		ColorInputs[1]->MaterialExpressionEditorY - ColorInputs[0]->MaterialExpressionEditorY >= 240);
	TestTrue(TEXT("Decal Color leaves room for all six pins"),
		ColorInputs[2]->MaterialExpressionEditorY - ColorInputs[1]->MaterialExpressionEditorY >= 240);
	TestTrue(TEXT("Vertex Color leaves room for all five pins"),
		ColorInputs[3]->MaterialExpressionEditorY - ColorInputs[2]->MaterialExpressionEditorY >= 208);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecRerouteGraphTest, "MaterialCodec.GraphCleanup.Reroute",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecRerouteGraphTest::RunTest(const FString& Parameters)
{
	if (!TestNotNull(TEXT("Editor engine"), GEditor))
	{
		return false;
	}
	TGuardValue<TObjectPtr<UTransactor>> TransactionBuffer(GEditor->Trans, GEditor->Trans);
	if (!GEditor->Trans)
	{
		// In a commandlet the editor engine does not create its normal undo buffer.
		UTransBuffer* Buffer = NewObject<UTransBuffer>();
		Buffer->Initialize(8 * 1024 * 1024);
		GEditor->Trans = Buffer;
	}
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transactional));
	UMaterialExpressionVectorParameter* Color = MakeExpression<UMaterialExpressionVectorParameter>(*Material, 0, 0);
	Color->ParameterName = TEXT("Long Surface Color Parameter");
	UMaterialExpressionAdd* First = MakeExpression<UMaterialExpressionAdd>(*Material, 1950, 160);
	UMaterialExpressionAdd* Second = MakeExpression<UMaterialExpressionAdd>(*Material, 1950, 560);
	UMaterialExpressionAdd* Nearby = MakeExpression<UMaterialExpressionAdd>(*Material, 480, 340);
	First->A.Connect(2, Color);
	Second->A.Connect(2, Color);
	Nearby->A.Connect(2, Color);
	Nearby->A.SetMask(1, 1, 0, 0, 0);
	UMaterialExpressionScalarParameter* Adjacent = MakeExpression<UMaterialExpressionScalarParameter>(*Material, 0, -2500);
	Nearby->B.Connect(0, Adjacent);
	UMaterialGraph* Graph = MakeGraph(*Material);

	const int32 Converted = MaterialCodec::GraphCleanup::RerouteLongWires(*Graph, {});
	if (!TestEqual(TEXT("Replaced two long wires"), Converted, 2))
	{
		return false;
	}
	const UMaterialExpressionNamedRerouteUsage* FirstUsage = Cast<UMaterialExpressionNamedRerouteUsage>(First->A.Expression);
	const UMaterialExpressionNamedRerouteUsage* SecondUsage = Cast<UMaterialExpressionNamedRerouteUsage>(Second->A.Expression);
	if (!TestNotNull(TEXT("First usage created"), FirstUsage) || !TestNotNull(TEXT("Second usage created"), SecondUsage))
	{
		return false;
	}
	TestTrue(TEXT("Both wires share one declaration"), FirstUsage->Declaration == SecondUsage->Declaration);
	TestEqual(TEXT("The declaration uses the source parameter name"), FirstUsage->Declaration->Name, Color->ParameterName);
	TestTrue(TEXT("Short wire remains direct"), Nearby->A.Expression == Color);
	TestTrue(TEXT("A tall single wire to the next column remains direct"), Nearby->B.Expression == Adjacent);
	const FExpressionInput Traced = First->A.GetTracedInput();
	TestTrue(TEXT("Reroute traces to the original source"), Traced.Expression == Color);
	TestEqual(TEXT("Reroute preserves output pin 2"), Traced.OutputIndex, 2);
	TestEqual(TEXT("Reroute preserves the original green mask"), Traced.MaskG, 1);
	TestEqual(TEXT("Unrelated custom mask is preserved"), Nearby->A.MaskR, 1);
	TestEqual(TEXT("Running reroute again adds no nodes"), MaterialCodec::GraphCleanup::RerouteLongWires(*Graph, {}), 0);
	TestTrue(TEXT("The reroute transaction can be undone"), GEditor->UndoTransaction());
	TestTrue(TEXT("One undo restores both original connections"), First->A.Expression == Color && Second->A.Expression == Color);
	TestTrue(TEXT("The reroute transaction can be redone"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redo restores the Named Reroute"), First->A.Expression && First->A.Expression->IsA<UMaterialExpressionNamedRerouteUsage>());

	TStrongObjectPtr<UMaterial> CustomMaterial(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transactional));
	UMaterialExpressionCustom* Patch = MakeExpression<UMaterialExpressionCustom>(*CustomMaterial, 0, 0);
	UMaterialExpressionCustom* Normal = MakeExpression<UMaterialExpressionCustom>(*CustomMaterial, 0, 480);
	Normal->Description = TEXT("Normal");
	UMaterialExpressionCustom* Consumer = MakeExpression<UMaterialExpressionCustom>(*CustomMaterial, 2400, 0);
	Consumer->Inputs[0].InputName = TEXT("Normal");
	Consumer->Inputs[0].Input.Connect(0, Patch);
	FCustomInput& OtherInput = Consumer->Inputs.AddDefaulted_GetRef();
	OtherInput.InputName = TEXT("Other");
	OtherInput.Input.Connect(0, Normal);
	UMaterialGraph* CustomGraph = MakeGraph(*CustomMaterial);
	if (TestEqual(TEXT("Both long Custom outputs are rerouted"), MaterialCodec::GraphCleanup::RerouteLongWires(*CustomGraph, {}), 2))
	{
		const UMaterialExpressionNamedRerouteUsage* PatchUsage =
			CastChecked<UMaterialExpressionNamedRerouteUsage>(Consumer->Inputs[0].Input.Expression);
		const UMaterialExpressionNamedRerouteUsage* NormalUsage =
			CastChecked<UMaterialExpressionNamedRerouteUsage>(OtherInput.Input.Expression);
		TestEqual(TEXT("An untitled Custom output uses the destination pin name"), PatchUsage->Declaration->Name, FName(TEXT("Normal")));
		TestEqual(TEXT("A duplicate Custom description gets a suffix"), NormalUsage->Declaration->Name, FName(TEXT("Normal_1")));
	}

	TStrongObjectPtr<UMaterial> TextureMaterial(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transactional));
	UMaterialExpressionTextureObjectParameter* Texture = MakeExpression<UMaterialExpressionTextureObjectParameter>(*TextureMaterial, 0, 0);
	Texture->ParameterName = TEXT("Surface Texture");
	UMaterialExpressionTextureSample* Sample = MakeExpression<UMaterialExpressionTextureSample>(*TextureMaterial, 2400, 0);
	Sample->TextureObject.Connect(0, Texture);
	UMaterialExpressionCustom* ColorResult = MakeExpression<UMaterialExpressionCustom>(*TextureMaterial, 0, 600);
	UMaterialExpressionComponentMask* Mask = MakeExpression<UMaterialExpressionComponentMask>(*TextureMaterial, 2400, 600);
	Mask->Input.Connect(0, ColorResult);
	UMaterialGraph* TextureGraph = MakeGraph(*TextureMaterial);
	TestEqual(TEXT("Reroute accepts both a texture object and a numeric output"),
		MaterialCodec::GraphCleanup::RerouteLongWires(*TextureGraph, {}), 2);
	const UMaterialExpressionNamedRerouteUsage* TextureUsage = Cast<UMaterialExpressionNamedRerouteUsage>(Sample->TextureObject.Expression);
	if (TestNotNull(TEXT("Texture sample uses the named reroute"), TextureUsage))
	{
		TestEqual(TEXT("Texture reroute carries the parameter name"), TextureUsage->Declaration->Name, Texture->ParameterName);
		TestTrue(TEXT("Texture input traces to the original object"), Sample->TextureObject.GetTracedInput().Expression == Texture);
	}
	const UMaterialExpressionNamedRerouteUsage* ResultUsage = Cast<UMaterialExpressionNamedRerouteUsage>(Mask->Input.Expression);
	if (TestNotNull(TEXT("Unnamed mask input uses the named reroute"), ResultUsage))
	{
		TestEqual(TEXT("A nameless destination uses the Custom result name"), ResultUsage->Declaration->Name, FName(TEXT("Result")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecInPlaceTest, "MaterialCodec.GraphCleanup.InPlace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecInPlaceTest::RunTest(const FString& Parameters)
{
	const FString FolderName = FTestAssetSandbox::UniqueName(TEXT("MaterialCodec"));
	const FTestAssetSandbox Sandbox(*FolderName);
	const FString Name = TEXT("M_Test");
	const FString PackageName = Sandbox.Folder() / Name;
	FString File;
	if (!TestTrue(TEXT("Resolve the test package filename"), FPackageName::TryConvertLongPackageNameToFilename(
		PackageName, File, FPackageName::GetAssetPackageExtension())))
	{
		return false;
	}
	const FString List = FPackageName::LongPackageNameToFilename(PackageName, TEXT(".txt"));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*List);
	};
	UPackage* Package = CreatePackage(*PackageName);
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(Package, *Name, RF_Public | RF_Standalone));
	UMaterialExpressionConstant3Vector* Color = MakeExpression<UMaterialExpressionConstant3Vector>(*Material, 400, 500);
	UMaterialExpressionAdd* Add = MakeExpression<UMaterialExpressionAdd>(*Material, 40, 350);
	Add->A.Connect(2, Color);
	Material->GetExpressionInputForProperty(MP_BaseColor)->Connect(0, Add);
	Material->EditorX = 1400;
	const FGuid Id = Color->GetMaterialExpressionId();
	const FString ObjectPath = Material->GetPathName();
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("Save test material"), UPackage::SavePackage(Package, Material.Get(), *File, SaveArgs))
		|| !TestTrue(TEXT("Write asset list"), FFileHelper::SaveStringToFile(ObjectPath, *List)))
	{
		return false;
	}
	TArray<uint8> Before;
	TestTrue(TEXT("Read original package"), FFileHelper::LoadFileToArray(Before, *File));

	UMaterialCodecCommandlet* Commandlet = NewObject<UMaterialCodecCommandlet>();
	AddExpectedError(TEXT("Cleanup requires one source"), EAutomationExpectedErrorFlags::Contains, 1);
	TestEqual(TEXT("Batch cleanup rejects a missing -InPlace switch"),
		Commandlet->Main(FString::Printf(TEXT("-Mode=Arrange -AssetList=\"%s\""), *List)), 1);
	TestEqual(TEXT("The rejected invocation leaves node positions intact"), Color->MaterialExpressionEditorX, 400);
	TestEqual(TEXT("Batch cleanup saves to the existing package"),
		Commandlet->Main(FString::Printf(TEXT("-Mode=Arrange -InPlace -AssetList=\"%s\""), *List)), 0);
	TArray<uint8> After;
	TestTrue(TEXT("Read updated package"), FFileHelper::LoadFileToArray(After, *File));
	TestTrue(TEXT("Layout changes reach disk"), Before != After);
	TestEqual(TEXT("Asset path remains the same"), Material->GetPathName(), ObjectPath);
	TestTrue(TEXT("Source identity survives"), Add->A.Expression == Color && Color->GetMaterialExpressionId() == Id);
	TestEqual(TEXT("The connection preserves its channel"), Add->A.OutputIndex, 2);
	TestTrue(TEXT("Source is placed left of its consumer"), Color->MaterialExpressionEditorX < Add->MaterialExpressionEditorX);
	TestEqual(TEXT("Scripting cleanup shares the same layout"), UMaterialCodecEditorLibrary::CleanupMaterial(Material.Get()), 0);
	return true;
}

#endif
