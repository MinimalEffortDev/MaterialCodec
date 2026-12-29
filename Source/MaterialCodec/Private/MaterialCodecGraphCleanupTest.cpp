#include "MaterialCodecGraphCleanup.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Editor.h"
#include "MaterialEditingLibrary.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode.h"
#include "MaterialGraph/MaterialGraphNode_Root.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Misc/AutomationTest.h"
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
		Material.MaterialGraph = NewObject<UMaterialGraph>(&Material, NAME_None, RF_Transactional);
		Material.MaterialGraph->Material = &Material;
		Material.MaterialGraph->RebuildGraph();
		return Material.MaterialGraph;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecArrangeGraphTest, "MaterialCodec.GraphCleanup.Arrange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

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
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCodecRerouteGraphTest, "MaterialCodec.GraphCleanup.Reroute",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCodecRerouteGraphTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transactional));
	UMaterialExpressionConstant3Vector* Color = MakeExpression<UMaterialExpressionConstant3Vector>(*Material, 0, 0);
	UMaterialExpressionAdd* First = MakeExpression<UMaterialExpressionAdd>(*Material, 1950, 160);
	UMaterialExpressionAdd* Second = MakeExpression<UMaterialExpressionAdd>(*Material, 1950, 560);
	UMaterialExpressionAdd* Nearby = MakeExpression<UMaterialExpressionAdd>(*Material, 480, 340);
	First->A.Connect(2, Color);
	Second->A.Connect(2, Color);
	Nearby->A.Connect(2, Color);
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
	TestTrue(TEXT("The usage points to a named declaration"), FirstUsage->Declaration && !FirstUsage->Declaration->Name.IsNone());
	TestTrue(TEXT("Short wire remains direct"), Nearby->A.Expression == Color);
	const FExpressionInput Traced = First->A.GetTracedInput();
	TestTrue(TEXT("Reroute traces to the original source"), Traced.Expression == Color);
	TestEqual(TEXT("Reroute preserves output pin 2"), Traced.OutputIndex, 2);
	TestEqual(TEXT("Reroute preserves the original green mask"), Traced.MaskG, Nearby->A.MaskG);
	TestEqual(TEXT("Running reroute again adds no nodes"), MaterialCodec::GraphCleanup::RerouteLongWires(*Graph, {}), 0);
	TestTrue(TEXT("The reroute transaction can be undone"), GEditor->UndoTransaction());
	TestTrue(TEXT("One undo restores both original connections"), First->A.Expression == Color && Second->A.Expression == Color);
	TestTrue(TEXT("The reroute transaction can be redone"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redo restores the Named Reroute"), First->A.Expression && First->A.Expression->IsA<UMaterialExpressionNamedRerouteUsage>());
	return true;
}

#endif
