#include "MaterialCodecGraphCleanup.h"

#include "EdGraph/EdGraphPin.h"
#include "GraphEditor.h"
#include "IMaterialEditor.h"
#include "Layout/SlateRect.h"
#include "MaterialEditingLibrary.h"
#include "MaterialEditorUtilities.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode.h"
#include "MaterialGraph/MaterialGraphNode_Comment.h"
#include "MaterialGraph/MaterialGraphNode_Root.h"
#include "MaterialGraph/MaterialGraphSchema.h"
#include "Materials/MaterialExpressionComposite.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "ScopedTransaction.h"

#define LOCTEXT_NAMESPACE "MaterialCodecGraphCleanup"

namespace MaterialCodec::GraphCleanup
{
namespace
{
	constexpr int32 Grid = 16;
	constexpr int32 ColumnGap = 144;
	constexpr int32 RowGap = 80;
	constexpr int32 LabelWidth = 224;
	constexpr int32 LabelHeight = 64;
	constexpr int32 LabelGap = 32;

	FIntPoint Position(const UEdGraphNode& Node)
	{
		return { Node.NodePosX, Node.NodePosY };
	}

	int32 GridUp(int32 Value)
	{
		return FMath::CeilToInt(static_cast<double>(Value) / Grid) * Grid;
	}

	FIntPoint NodeSize(const UEdGraphNode& Node, const TSharedPtr<SGraphEditor>& Editor)
	{
		FSlateRect Bounds;
		if (Editor && Editor->GetBoundsForNode(&Node, Bounds, 0.0f)
			&& Bounds.Right > Bounds.Left && Bounds.Bottom > Bounds.Top)
		{
			return { FMath::CeilToInt(Bounds.Right - Bounds.Left), FMath::CeilToInt(Bounds.Bottom - Bounds.Top) };
		}
		if (Node.NodeWidth > 0 && Node.NodeHeight > 0)
		{
			return { Node.NodeWidth, Node.NodeHeight };
		}
		const UMaterialGraphNode* MaterialNode = Cast<UMaterialGraphNode>(&Node);
		if (MaterialNode && MaterialNode->MaterialExpression && MaterialNode->MaterialExpression->IsA<UMaterialExpressionRerouteBase>())
		{
			return { LabelWidth, LabelHeight };
		}
		return { 304, FMath::Max(144, 40 + Node.Pins.Num() * 26) };
	}

	bool Overlaps(const FIntRect& A, const FIntRect& B, int32 Padding = 0)
	{
		return A.Min.X < B.Max.X + Padding && A.Max.X + Padding > B.Min.X
			&& A.Min.Y < B.Max.Y + Padding && A.Max.Y + Padding > B.Min.Y;
	}

	bool OverlapsAny(const FIntRect& Box, const TArray<FIntRect>& Others, int32 Padding = 0)
	{
		return Others.ContainsByPredicate([&Box, Padding](const FIntRect& Other) { return Overlaps(Box, Other, Padding); });
	}

	bool NodeOrder(const UEdGraphNode& A, const UEdGraphNode& B)
	{
		if (A.NodePosY != B.NodePosY)
		{
			return A.NodePosY < B.NodePosY;
		}
		if (A.NodePosX != B.NodePosX)
		{
			return A.NodePosX < B.NodePosX;
		}
		return A.NodeGuid < B.NodeGuid;
	}

	UMaterialExpression* GetExpression(const UEdGraphNode* Node)
	{
		const UMaterialGraphNode* MaterialNode = Cast<UMaterialGraphNode>(Node);
		return MaterialNode ? MaterialNode->MaterialExpression.Get() : nullptr;
	}

	void MoveNode(UEdGraphNode& Node, FIntPoint Next)
	{
		Node.Modify();
		Node.NodePosX = Next.X;
		Node.NodePosY = Next.Y;
		if (UMaterialExpression* Expression = GetExpression(&Node))
		{
			Expression->Modify();
			Expression->MaterialExpressionEditorX = Next.X;
			Expression->MaterialExpressionEditorY = Next.Y;
		}
	}

	struct FLayoutItem
	{
		UEdGraphNode* Node;
		FIntRect Bounds;
		bool bFixed;
		int32 Depth = 0;
		TArray<int32> Inputs;
		TArray<int32> Outputs;
	};

	void AddDependency(TArray<FLayoutItem>& Items, int32 From, int32 To)
	{
		if (From != To)
		{
			Items[From].Outputs.AddUnique(To);
			Items[To].Inputs.AddUnique(From);
		}
	}

	void AddComponent(const TArray<FLayoutItem>& Items, int32 Head, TBitArray<>& Visited, TArray<int32>& Members)
	{
		Members.Reset();
		Members.Add(Head);
		Visited[Head] = true;
		for (int32 Cursor = 0; Cursor < Members.Num(); ++Cursor)
		{
			const FLayoutItem& Item = Items[Members[Cursor]];
			for (const TArray<int32>* Neighbors : { &Item.Inputs, &Item.Outputs })
			{
				for (int32 Neighbor : *Neighbors)
				{
					if (!Visited[Neighbor])
					{
						Visited[Neighbor] = true;
						Members.Add(Neighbor);
					}
				}
			}
		}
	}

	void PlanComponent(TArray<FLayoutItem>& Items, const TArray<int32>& Members, TArray<FIntRect>& Occupied,
		TMap<UEdGraphNode*, FIntPoint>& Moves)
	{
		TMap<int32, int32> Pending;
		TArray<int32> Ready;
		for (int32 Index : Members)
		{
			Pending.Add(Index, Items[Index].Outputs.Num());
			if (Items[Index].Outputs.IsEmpty())
			{
				Ready.Add(Index);
			}
		}
		for (int32 Cursor = 0; Cursor < Ready.Num(); ++Cursor)
		{
			const FLayoutItem& Item = Items[Ready[Cursor]];
			for (int32 Parent : Item.Inputs)
			{
				Items[Parent].Depth = FMath::Max(Items[Parent].Depth, Item.Depth + 1);
				if (--Pending.FindChecked(Parent) == 0)
				{
					Ready.Add(Parent);
				}
			}
		}
		if (Ready.Num() != Members.Num())
		{
			for (int32 Index : Members)
			{
				Occupied.Add(Items[Index].Bounds);
			}
			return;
		}

		int32 MaxDepth = 0;
		FIntPoint Origin(MAX_int32, MAX_int32);
		int32 Anchor = INDEX_NONE;
		for (int32 Index : Members)
		{
			const FLayoutItem& Item = Items[Index];
			MaxDepth = FMath::Max(MaxDepth, Item.Depth);
			Origin.X = FMath::Min(Origin.X, Item.Bounds.Min.X);
			Origin.Y = FMath::Min(Origin.Y, Item.Bounds.Min.Y);
			if (Item.bFixed && (Anchor == INDEX_NONE || Item.Depth < Items[Anchor].Depth
				|| (Item.Depth == Items[Anchor].Depth && Item.Node->IsA<UMaterialGraphNode_Root>())))
			{
				Anchor = Index;
			}
		}

		TArray<TArray<int32>> Columns;
		Columns.SetNum(MaxDepth + 1);
		TArray<int32> Widths;
		Widths.Init(0, Columns.Num());
		TArray<int32> Offsets;
		Offsets.Init(0, Columns.Num());
		for (int32 Index : Members)
		{
			const FLayoutItem& Item = Items[Index];
			Columns[Item.Depth].Add(Index);
			Widths[Item.Depth] = FMath::Max(Widths[Item.Depth], Item.Bounds.Width());
		}
		for (int32 Depth = MaxDepth - 1; Depth >= 0; --Depth)
		{
			Offsets[Depth] = Offsets[Depth + 1] + GridUp(Widths[Depth + 1] + ColumnGap);
		}
		if (Anchor != INDEX_NONE)
		{
			Origin.X = Items[Anchor].Bounds.Min.X - Offsets[Items[Anchor].Depth];
		}

		for (int32 Depth = 0; Depth < Columns.Num(); ++Depth)
		{
			TArray<int32>& Column = Columns[Depth];
			Column.Sort();
			int32 Y = GridUp(Origin.Y);
			for (int32 Index : Column)
			{
				const FLayoutItem& Item = Items[Index];
				if (Item.bFixed)
				{
					continue;
				}
				const int32 X = GridUp(Origin.X + Offsets[Depth]);
				const FIntPoint Size = Item.Bounds.Max - Item.Bounds.Min;
				for (bool bCollision = true; bCollision;)
				{
					bCollision = false;
					const FIntRect Box(FIntPoint(X, Y), FIntPoint(X, Y) + Size);
					for (const FIntRect& Other : Occupied)
					{
						if (Overlaps(Box, Other, Grid))
						{
							Y = GridUp(FMath::Max(Y, Other.Max.Y + RowGap));
							bCollision = true;
						}
					}
				}
				const FIntPoint Next(X, Y);
				Occupied.Emplace(Next, Next + Size);
				if (Next != Item.Bounds.Min)
				{
					Moves.Add(Item.Node, Next);
				}
				Y = GridUp(Y + Size.Y + RowGap);
			}
		}
	}

	bool IsDataPin(const UEdGraphPin& Pin)
	{
		return !Pin.bHidden && !Pin.bOrphanedPin && Pin.PinType.PinCategory != UMaterialGraphSchema::PC_Exec;
	}

	FExpressionInput* FindInput(UMaterialGraph& Graph, const UEdGraphPin& Pin)
	{
		if (UMaterialExpression* Expression = GetExpression(Pin.GetOwningNode()))
		{
			return Pin.SourceIndex >= 0 ? Expression->GetInput(Pin.SourceIndex) : nullptr;
		}
		if (Graph.RootNode == Pin.GetOwningNode() && Graph.MaterialInputs.IsValidIndex(Pin.SourceIndex))
		{
			return &Graph.MaterialInputs[Pin.SourceIndex].GetExpressionInput(Graph.Material);
		}
		return nullptr;
	}

	bool IsOrdinaryExpression(const UMaterialExpression* Expression)
	{
		return Expression && !Expression->IsA<UMaterialExpressionRerouteBase>()
			&& !Expression->IsA<UMaterialExpressionComposite>() && !Expression->IsA<UMaterialExpressionPinBase>();
	}

	bool CanReroute(UMaterialGraph& Graph, UEdGraphPin& Source, UEdGraphPin& Target)
	{
		if (!IsDataPin(Target) || Target.Direction != EGPD_Input || Target.LinkedTo.Num() != 1
			|| Target.GetOwningNode()->GetGraph() != &Graph
			|| (Target.GetOwningNode() != Graph.RootNode && !IsOrdinaryExpression(GetExpression(Target.GetOwningNode()))))
		{
			return false;
		}
		UMaterialExpression* Expression = GetExpression(Source.GetOwningNode());
		const FExpressionInput* Input = FindInput(Graph, Target);
		const TArray<FExpressionOutput>& Outputs = Expression->GetOutputs();
		if (!Input || Input->Expression != Expression || !Outputs.IsValidIndex(Source.SourceIndex)
			|| Input->OutputIndex != Source.SourceIndex)
		{
			return false;
		}
		const FExpressionOutput& Output = Outputs[Source.SourceIndex];
		return Input->Mask == Output.Mask && Input->MaskR == Output.MaskR
			&& Input->MaskG == Output.MaskG && Input->MaskB == Output.MaskB && Input->MaskA == Output.MaskA;
	}

	TOptional<FIntPoint> FindLabelPosition(FIntPoint Preferred, TArray<FIntRect>& Occupied)
	{
		Preferred.X = GridUp(Preferred.X);
		Preferred.Y = GridUp(Preferred.Y);
		for (int32 Step = 0; Step < 7; ++Step)
		{
			const int32 Offset = ((Step + 1) / 2) * (LabelHeight + LabelGap) * (Step % 2 ? 1 : -1);
			const FIntPoint Next(Preferred.X, Preferred.Y + Offset);
			const FIntRect Bounds(Next, Next + FIntPoint(LabelWidth, LabelHeight));
			if (!OverlapsAny(Bounds, Occupied, Grid))
			{
				Occupied.Add(Bounds);
				return Next;
			}
		}
		return {};
	}

	UEdGraphPin* FindPin(UMaterialExpression& Expression, EEdGraphPinDirection Direction)
	{
		if (UEdGraphNode* Node = Expression.GraphNode)
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin->Direction == Direction && IsDataPin(*Pin))
				{
					return Pin;
				}
			}
		}
		return nullptr;
	}

	template<typename T>
	T* CreateReroute(UMaterialGraph& Graph, FIntPoint Next)
	{
		T* Expression = CastChecked<T>(UMaterialEditingLibrary::CreateMaterialExpressionEx(
			Graph.Material, Graph.MaterialFunction, T::StaticClass(), nullptr, Next.X, Next.Y, false));
		Graph.AddExpression(Expression, false);
		return Expression;
	}

	void RemoveReroute(UMaterialGraph& Graph, UMaterialExpression& Expression)
	{
		if (Expression.GraphNode)
		{
			Graph.RemoveNode(Expression.GraphNode);
			Expression.GraphNode = nullptr;
		}
		Graph.Material->GetExpressionCollection().RemoveExpression(&Expression);
	}

	struct FWire
	{
		UEdGraphPin* Target;
		FIntPoint UsagePosition;
	};

	struct FWireGroup
	{
		UEdGraphPin* Source;
		FIntPoint DeclarationPosition;
		TArray<FWire> Wires;
	};

	FString RouteName(const UEdGraphPin& Source)
	{
		FString Name = Source.GetOwningNode()->GetNodeTitle(ENodeTitleType::ListView).ToString();
		int32 LineEnd = INDEX_NONE;
		if (Name.FindChar(TEXT('\n'), LineEnd))
		{
			Name.LeftInline(LineEnd);
		}
		FString PinName = Source.PinFriendlyName.IsEmpty() ? Source.PinName.ToString() : Source.PinFriendlyName.ToString();
		if (!PinName.IsEmpty() && !Source.PinName.IsNone() && !Name.EndsWith(PinName))
		{
			Name += TEXT(" ") + PinName;
		}
		return Name.IsEmpty() ? TEXT("Signal") : Name.Left(42);
	}
}

int32 Arrange(UMaterialGraph& Graph, const TSet<UEdGraphNode*>& Selection)
{
	if (!Graph.bEditable || !Graph.Material)
	{
		return 0;
	}
	const TSharedPtr<SGraphEditor> Editor = SGraphEditor::FindGraphEditorForGraph(&Graph);
	TArray<FIntRect> CommentBounds;
	TArray<UEdGraphNode*> Sorted;
	for (UEdGraphNode* Node : Graph.Nodes)
	{
		if (Node && Node->IsA<UMaterialGraphNode_Comment>())
		{
			const FIntPoint Origin = Position(*Node);
			CommentBounds.Emplace(Origin, Origin + NodeSize(*Node, Editor));
		}
		else if (Node && (GetExpression(Node) || Node == Graph.RootNode))
		{
			Sorted.Add(Node);
		}
	}
	Sorted.Sort(NodeOrder);
	TArray<FIntRect> Occupied = CommentBounds;
	TArray<FLayoutItem> Items;
	TMap<const UEdGraphNode*, int32> Indices;
	for (UEdGraphNode* Node : Sorted)
	{
		const FIntPoint Origin = Position(*Node);
		const FIntRect Bounds(Origin, Origin + NodeSize(*Node, Editor));
		const bool bFixed = Node == Graph.RootNode || Cast<UMaterialExpressionPinBase>(GetExpression(Node))
			|| Cast<UMaterialExpressionFunctionOutput>(GetExpression(Node))
			|| (!Selection.IsEmpty() && !Selection.Contains(Node)) || OverlapsAny(Bounds, CommentBounds);
		Indices.Add(Node, Items.Num());
		Items.Add({ Node, Bounds, bFixed });
		if (bFixed)
		{
			Occupied.Add(Bounds);
		}
	}
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		const UEdGraphNode* Node = Items[Index].Node;
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin->Direction == EGPD_Output && IsDataPin(*Pin))
			{
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
				{
					if (const int32* To = Indices.Find(Linked->GetOwningNode()))
					{
						AddDependency(Items, Index, *To);
					}
				}
			}
		}
		if (const UMaterialExpressionNamedRerouteUsage* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(GetExpression(Node)))
		{
			if (Usage->Declaration)
			{
				if (const int32* From = Indices.Find(Usage->Declaration->GraphNode))
				{
					AddDependency(Items, *From, Index);
				}
			}
		}
	}

	TMap<UEdGraphNode*, FIntPoint> Moves;
	TBitArray<> Visited(false, Items.Num());
	TArray<int32> Members;
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		if (!Visited[Index])
		{
			AddComponent(Items, Index, Visited, Members);
			PlanComponent(Items, Members, Occupied, Moves);
		}
	}
	if (!Moves.IsEmpty())
	{
		const FScopedTransaction Transaction(LOCTEXT("ArrangeNodesTransaction", "Arrange Material Nodes"));
		Graph.Modify();
		for (const TPair<UEdGraphNode*, FIntPoint>& Move : Moves)
		{
			MoveNode(*Move.Key, Move.Value);
		}
		Graph.MaterialDirtyDelegate.ExecuteIfBound();
		Graph.NotifyGraphChanged();
	}
	return Moves.Num();
}

int32 RerouteLongWires(UMaterialGraph& Graph, const TSet<UEdGraphNode*>& Selection)
{
	if (!Graph.bEditable || !Graph.Material)
	{
		return 0;
	}
	const TSharedPtr<SGraphEditor> Editor = SGraphEditor::FindGraphEditorForGraph(&Graph);
	TArray<FIntRect> Occupied;
	TMap<const UEdGraphNode*, FIntRect> Bounds;
	TArray<UEdGraphNode*> Sources;
	for (UEdGraphNode* Node : Graph.Nodes)
	{
		if (Node)
		{
			const FIntPoint Origin = Position(*Node);
			const FIntRect Box(Origin, Origin + NodeSize(*Node, Editor));
			Bounds.Add(Node, Box);
			Occupied.Add(Box);
			if (IsOrdinaryExpression(GetExpression(Node)) && (Selection.IsEmpty() || Selection.Contains(Node)))
			{
				Sources.Add(Node);
			}
		}
	}
	Sources.Sort(NodeOrder);
	TArray<FWireGroup> Plan;
	for (UEdGraphNode* Node : Sources)
	{
		const FIntRect& From = Bounds.FindChecked(Node);
		for (UEdGraphPin* Source : Node->Pins)
		{
			if (Source->Direction != EGPD_Output || !IsDataPin(*Source) || Source->LinkedTo.IsEmpty())
			{
				continue;
			}
			const EMaterialValueType Type = UMaterialGraphSchema::GetMaterialIOValueType(Source);
			if ((Type & MCT_Float) == 0)
			{
				continue;
			}
			TArray<UEdGraphPin*> Distant;
			bool bVeryLong = false;
			for (UEdGraphPin* Target : Source->LinkedTo)
			{
				UEdGraphNode* Destination = Target->GetOwningNode();
				if ((!Selection.IsEmpty() && !Selection.Contains(Destination)) || !CanReroute(Graph, *Source, *Target))
				{
					continue;
				}
				const FIntRect& To = Bounds.FindChecked(Destination);
				const int32 Length = FMath::Abs(To.Min.X - From.Max.X) + FMath::Abs(To.Min.Y - From.Min.Y);
				if (Length >= 1000)
				{
					Distant.Add(Target);
					bVeryLong |= Length >= 1600;
				}
			}
			if (Distant.IsEmpty() || (Distant.Num() == 1 && !bVeryLong))
			{
				continue;
			}
			Distant.Sort([](const UEdGraphPin& A, const UEdGraphPin& B)
			{
				return A.GetOwningNode() == B.GetOwningNode() ? A.SourceIndex < B.SourceIndex
					: NodeOrder(*A.GetOwningNode(), *B.GetOwningNode());
			});

			const int32 OccupiedBefore = Occupied.Num();
			const TOptional<FIntPoint> DeclarationPosition = FindLabelPosition(
				{ From.Max.X + LabelGap, From.Min.Y }, Occupied);
			if (!DeclarationPosition)
			{
				continue;
			}
			FWireGroup Group{ Source, DeclarationPosition.GetValue(), {} };
			for (UEdGraphPin* Target : Distant)
			{
				const FIntRect& To = Bounds.FindChecked(Target->GetOwningNode());
				const TOptional<FIntPoint> Location = FindLabelPosition(
					{ To.Min.X - LabelWidth - LabelGap, To.Min.Y + FMath::Min(Target->SourceIndex, 8) * Grid }, Occupied);
				if (Location)
				{
					Group.Wires.Add({ Target, Location.GetValue() });
				}
			}
			if (Group.Wires.IsEmpty())
			{
				Occupied.SetNum(OccupiedBefore);
			}
			else
			{
				Plan.Add(MoveTemp(Group));
			}
		}
	}
	if (Plan.IsEmpty())
	{
		return 0;
	}

	FScopedTransaction Transaction(LOCTEXT("RerouteWiresTransaction", "Reroute Long Material Wires"));
	Graph.Modify();
	Graph.Material->Modify();
	Graph.Material->GetEditorOnlyData()->Modify();
	int32 Changed = 0;
	for (FWireGroup& Group : Plan)
	{
		UMaterialExpressionNamedRerouteDeclaration* Declaration = CreateReroute<UMaterialExpressionNamedRerouteDeclaration>(
			Graph, Group.DeclarationPosition);
		Declaration->SetEditableName(RouteName(*Group.Source));
		UEdGraphPin* DeclarationInput = FindPin(*Declaration, EGPD_Input);
		if (!DeclarationInput)
		{
			RemoveReroute(Graph, *Declaration);
			continue;
		}
		int32 Replaced = 0;
		for (FWire& Wire : Group.Wires)
		{
			UMaterialExpressionNamedRerouteUsage* Usage = CreateReroute<UMaterialExpressionNamedRerouteUsage>(Graph, Wire.UsagePosition);
			Usage->SetDeclaration(Declaration);
			UEdGraphPin* UsageOutput = FindPin(*Usage, EGPD_Output);
			if (!UsageOutput)
			{
				RemoveReroute(Graph, *Usage);
				continue;
			}
			Group.Source->BreakLinkTo(Wire.Target);
			UsageOutput->MakeLinkTo(Wire.Target);
			++Replaced;
		}
		if (Replaced == 0)
		{
			RemoveReroute(Graph, *Declaration);
		}
		else
		{
			Group.Source->MakeLinkTo(DeclarationInput);
			Changed += Replaced;
		}
	}
	if (Changed > 0)
	{
		if (const TSharedPtr<IMaterialEditor> EditorToolkit = FMaterialEditorUtilities::GetIMaterialEditorForObject(&Graph))
		{
			EditorToolkit->UpdateMaterialAfterGraphChange();
		}
		else
		{
			Graph.LinkMaterialExpressionsFromGraph();
		}
		Graph.NotifyGraphChanged();
	}
	else
	{
		Transaction.Cancel();
	}
	return Changed;
}
}

#undef LOCTEXT_NAMESPACE
