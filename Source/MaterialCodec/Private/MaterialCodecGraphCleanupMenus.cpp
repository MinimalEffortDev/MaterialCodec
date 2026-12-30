#include "MaterialCodecGraphCleanup.h"

#include "Framework/Notifications/NotificationManager.h"
#include "IMaterialEditor.h"
#include "MaterialGraph/MaterialGraph.h"
#include "Styling/AppStyle.h"
#include "Toolkits/AssetEditorToolkitMenuContext.h"
#include "ToolMenus.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "MaterialCodecGraphCleanup"

namespace MaterialCodec::GraphCleanup
{
namespace
{
	enum class EOperation
	{
		Arrange,
		Reroute
	};

	bool ResolveScope(const IMaterialEditor& Editor, UMaterialGraph*& Graph, TSet<UEdGraphNode*>& Selection)
	{
		const UMaterial* Material = Cast<UMaterial>(Editor.GetMaterialInterface());
		if (!Material)
		{
			return false;
		}
		for (UObject* Object : Editor.GetSelectedNodes())
		{
			UEdGraphNode* Node = Cast<UEdGraphNode>(Object);
			UMaterialGraph* SelectedGraph = Node ? Cast<UMaterialGraph>(Node->GetGraph()) : nullptr;
			if (!SelectedGraph || (Graph && Graph != SelectedGraph) || SelectedGraph->Material != Material)
			{
				return false;
			}
			Graph = SelectedGraph;
			Selection.Add(Node);
		}
		if (!Graph)
		{
			Graph = Material->MaterialGraph;
		}
		return Graph && Graph->bEditable;
	}

	bool CanRun(TWeakPtr<IMaterialEditor> WeakEditor)
	{
		if (const TSharedPtr<IMaterialEditor> Editor = WeakEditor.Pin())
		{
			TSet<UEdGraphNode*> Selection;
			UMaterialGraph* Graph = nullptr;
			return ResolveScope(*Editor, Graph, Selection);
		}
		return false;
	}

	void Run(TWeakPtr<IMaterialEditor> WeakEditor, EOperation Operation)
	{
		const TSharedPtr<IMaterialEditor> Editor = WeakEditor.Pin();
		TSet<UEdGraphNode*> Selection;
		UMaterialGraph* Graph = nullptr;
		if (!Editor || !ResolveScope(*Editor, Graph, Selection))
		{
			return;
		}
		const bool bArrange = Operation == EOperation::Arrange;
		const int32 Count = bArrange ? Arrange(*Graph, Selection) : RerouteLongWires(*Graph, Selection);
		const FText Message = bArrange
			? FText::Format(LOCTEXT("ArrangedCount", "Moved {0} {0}|plural(one=node,other=nodes)."), FText::AsNumber(Count))
			: FText::Format(LOCTEXT("ReroutedCount", "Rerouted {0} {0}|plural(one=wire,other=wires)."), FText::AsNumber(Count));
		FNotificationInfo Notification(Message);
		Notification.ExpireDuration = 3.0f;
		FSlateNotificationManager::Get().AddNotification(Notification);
	}

	void AddButton(FToolMenuSection& Section, TWeakPtr<IMaterialEditor> Editor, EOperation Operation,
		FName Name, const FText& Label, const FText& Tooltip, FName Icon)
	{
		Section.AddEntry(FToolMenuEntry::InitToolBarButton(Name,
			FUIAction(FExecuteAction::CreateStatic(&Run, Editor, Operation), FCanExecuteAction::CreateStatic(&CanRun, Editor)),
			Label, Tooltip, FSlateIcon(FAppStyle::GetAppStyleSetName(), Icon)));
	}
}

void RegisterMenus()
{
	UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu(TEXT("AssetEditor.MaterialEditor.ToolBar"));
	Toolbar->FindOrAddSection(TEXT("MaterialCodec")).AddDynamicEntry(TEXT("MaterialCodec.GraphCleanup"),
		FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& Section)
		{
			const UAssetEditorToolkitMenuContext* Context = Section.FindContext<UAssetEditorToolkitMenuContext>();
			const TSharedPtr<FAssetEditorToolkit> Toolkit = Context ? Context->Toolkit.Pin() : nullptr;
			if (!Toolkit || Toolkit->GetToolkitFName() != TEXT("MaterialEditor"))
			{
				return;
			}

			const TWeakPtr<IMaterialEditor> Editor = StaticCastSharedPtr<IMaterialEditor>(Toolkit);
			AddButton(Section, Editor, EOperation::Arrange, TEXT("MaterialCodec.ArrangeNodes"),
				LOCTEXT("ArrangeNodes", "Arrange Nodes"),
				LOCTEXT("ArrangeNodesTip", "Space and align selected nodes. With no selection, arrange the root graph."),
				TEXT("GraphEditor.AlignNodesLeft"));
			AddButton(Section, Editor, EOperation::Reroute, TEXT("MaterialCodec.RerouteLongWires"),
				LOCTEXT("RerouteLongWires", "Reroute Long Wires"),
				LOCTEXT("RerouteLongWiresTip", "Replace long numeric and texture-object wires between selected nodes with Named Reroutes. With no selection, use the root graph."),
				TEXT("Icons.Link"));
		}));
}
}

#undef LOCTEXT_NAMESPACE
