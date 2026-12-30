#include "MaterialCodecGraphCleanup.h"

#include "Algo/Count.h"
#include "EdGraph/EdGraphPin.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditor.h"
#include "IMaterialEditor.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Layout/SlateRect.h"
#include "MaterialEditingLibrary.h"
#include "MaterialEditorUtilities.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode.h"
#include "MaterialGraph/MaterialGraphNode_Comment.h"
#include "MaterialGraph/MaterialGraphNode_Root.h"
#include "MaterialGraph/MaterialGraphSchema.h"
#include "Materials/MaterialExpressionComposite.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialFunction.h"
#include "ScopedTransaction.h"
#include "SGraphNode.h"

#define LOCTEXT_NAMESPACE "MaterialCodecGraphCleanup"

namespace MaterialCodec::GraphCleanup
{
namespace
{
	constexpr int32 Grid = 16;
	constexpr int32 ColumnGap = 288;
	constexpr int32 RowGap = 24;
	constexpr int32 LabelGap = 32;

	FIntPoint Position(const UEdGraphNode& Node)
	{
		return { Node.NodePosX, Node.NodePosY };
	}

	int32 GridUp(int32 Value)
	{
		return FMath::CeilToInt(static_cast<double>(Value) / Grid) * Grid;
	}

	FIntPoint LabelSize(const FString& Name)
	{
		return { FMath::Max(96, 64 + Name.Len() * 12), 56 };
	}

	FIntPoint NodeSize(UEdGraphNode& Node, const TSharedPtr<SGraphEditor>& Editor)
	{
		const UMaterialGraphNode* MaterialNode = Cast<UMaterialGraphNode>(&Node);
		const UMaterialExpression* Expression = MaterialNode ? MaterialNode->MaterialExpression.Get() : nullptr;
		const int32 OutputCount = Expression ? Algo::CountIf(Node.Pins, [](const UEdGraphPin* Pin)
		{
			return Pin->Direction == EGPD_Output && Pin->PinType.PinCategory != UMaterialGraphSchema::PC_Exec;
		}) : 0;
		// Detached widgets can undermeasure the rows of multi-channel outputs in the graph panel.
		const int32 OutputHeight = OutputCount >= 5 ? 48 + OutputCount * 32 : 0;
		FSlateRect Bounds;
		if (Editor && Editor->GetBoundsForNode(&Node, Bounds, 0.0f)
			&& Bounds.Right > Bounds.Left && Bounds.Bottom > Bounds.Top)
		{
			return { FMath::CeilToInt(Bounds.Right - Bounds.Left),
				FMath::Max(OutputHeight, FMath::CeilToInt(Bounds.Bottom - Bounds.Top)) };
		}
		if (Node.IsA<UMaterialGraphNode_Comment>() && Node.NodeWidth > 0 && Node.NodeHeight > 0)
		{
			return { Node.NodeWidth, Node.NodeHeight };
		}
		// A detached widget can be measured without opening a graph editor or drawing a preview.
		if (!Editor && Node.GetSchema() && FSlateApplication::IsInitialized() && FSlateApplication::Get().GetRenderer())
		{
			if (const TSharedPtr<SGraphNode> Widget = Node.CreateVisualWidget())
			{
				Widget->SlatePrepass(1.0f);
				const FVector2D Size = Widget->GetDesiredSize();
				if (Size.X > 0 && Size.Y > 0)
				{
					return { FMath::CeilToInt32(Size.X), FMath::Max(OutputHeight, FMath::CeilToInt32(Size.Y)) };
				}
			}
		}

		TArray<FString> TitleLines;
		Node.GetNodeTitle(ENodeTitleType::FullTitle).ToString().ParseIntoArrayLines(TitleLines);
		if (Expression && Expression->IsA<UMaterialExpressionNamedRerouteBase>())
		{
			return LabelSize(TitleLines.IsEmpty() ? FString() : TitleLines[0]);
		}
		int32 Width = 120;
		for (const FString& Line : TitleLines)
		{
			Width = FMath::Max(Width, 56 + Line.Len() * 12);
		}
		int32 PinRows[2] = {};
		int32 PinWidths[2] = {};
		const UMaterialGraph* Graph = Cast<UMaterialGraph>(Node.GetGraph());
		const bool bRoot = Graph && Graph->RootNode == &Node;
		for (const UEdGraphPin* Pin : Node.Pins)
		{
			if (Pin->bHidden || (bRoot && Graph->MaterialInputs.IsValidIndex(Pin->SourceIndex)
				&& !Graph->MaterialInputs[Pin->SourceIndex].IsVisiblePin(Graph->Material)))
			{
				continue;
			}
			const int32 Side = Pin->Direction == EGPD_Output ? 1 : 0;
			++PinRows[Side];
			const int32 NameLength = Pin->PinFriendlyName.IsEmpty() ? Pin->PinName.GetStringLength()
				: Pin->PinFriendlyName.ToString().Len();
			const int32 ValueLength = Pin->LinkedTo.IsEmpty() ? Pin->DefaultValue.Len() : 0;
			PinWidths[Side] = FMath::Max(PinWidths[Side], 28 + 9 * (NameLength + ValueLength));
		}
		Width = FMath::Max(Width, 24 + PinWidths[0] + PinWidths[1]);
		int32 Height = 36 + 18 * FMath::Max(0, TitleLines.Num() - 1) + 24 * FMath::Max(PinRows[0], PinRows[1]);
		if (Expression && Expression->ShouldShowPreview())
		{
			Width = FMath::Max(Width, 152);
			Height += 112;
		}
		if (const UMaterialExpressionCustom* Custom = Cast<UMaterialExpressionCustom>(Expression))
		{
			Height += 24;
			if (Custom->ShowCode)
			{
				TArray<FString> Lines;
				Custom->Code.ParseIntoArrayLines(Lines, false);
				for (const FString& Line : Lines)
				{
					Width = FMath::Max(Width, 64 + Line.Replace(TEXT("\t"), TEXT("    ")).Len() * 10);
				}
				Height += 48 + Lines.Num() * 20;
			}
		}
		return { Width, FMath::Max3(56, Height, OutputHeight) };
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
		TMap<int32, int32> ConsumerPins;
		int32 FirstInputPin = MAX_int32;
		int32 LastInputPin = 0;
		FIntPoint Planned;
	};

	void AddDependency(TArray<FLayoutItem>& Items, int32 From, int32 To, int32 PinIndex)
	{
		if (From != To)
		{
			Items[From].Outputs.AddUnique(To);
			Items[To].Inputs.AddUnique(From);
			int32& FirstPin = Items[From].ConsumerPins.FindOrAdd(To, PinIndex);
			FirstPin = FMath::Min(FirstPin, PinIndex);
			Items[To].FirstInputPin = FMath::Min(Items[To].FirstInputPin, PinIndex);
			Items[To].LastInputPin = FMath::Max(Items[To].LastInputPin, PinIndex);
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

		for (TArray<int32>& Column : Columns)
		{
			const auto PreferredCenter = [&Items, &Origin](int32 Index)
			{
				const FLayoutItem& Item = Items[Index];
				if (Item.Outputs.IsEmpty())
				{
					return static_cast<double>(Origin.Y) + Item.Bounds.Height() / 2.0;
				}
				double Sum = 0;
				for (int32 Consumer : Item.Outputs)
				{
					const FLayoutItem& Target = Items[Consumer];
					const double PinOffset = Item.ConsumerPins.FindChecked(Consumer)
						- (Target.FirstInputPin + Target.LastInputPin) / 2.0;
					Sum += Target.Planned.Y + Target.Bounds.Height() / 2.0 + PinOffset * 20.0;
				}
				return Sum / Item.Outputs.Num();
			};
			TMap<int32, double> Centers;
			TArray<int32> Movable;
			for (int32 Index : Column)
			{
				if (!Items[Index].bFixed)
				{
					Movable.Add(Index);
					Centers.Add(Index, PreferredCenter(Index));
				}
			}
			Movable.Sort([&Centers](int32 A, int32 B)
			{
				const double YA = Centers.FindChecked(A);
				const double YB = Centers.FindChecked(B);
				return YA == YB ? A < B : YA < YB;
			});

			// Fit touching rows as a block so fan-in extends on both sides of the consumer.
			struct FRowBlock
			{
				int32 Count;
				double Sum;
				double Start() const { return Sum / Count; }
			};
			TArray<FRowBlock> Blocks;
			int32 OffsetY = 0;
			for (int32 Index : Movable)
			{
				const int32 Height = Items[Index].Bounds.Height();
				Blocks.Add({ 1, Centers.FindChecked(Index) - Height / 2.0 - OffsetY });
				while (Blocks.Num() > 1 && Blocks.Last(1).Start() > Blocks.Last().Start())
				{
					const FRowBlock Tail = Blocks.Pop();
					Blocks.Last().Count += Tail.Count;
					Blocks.Last().Sum += Tail.Sum;
				}
				OffsetY += GridUp(Height + RowGap);
			}
			TArray<int32> PreferredRows;
			OffsetY = 0;
			for (const FRowBlock& Block : Blocks)
			{
				const int32 StartY = GridUp(FMath::RoundToInt(Block.Start()));
				for (int32 Row = 0; Row < Block.Count; ++Row)
				{
					PreferredRows.Add(StartY + OffsetY);
					OffsetY += GridUp(Items[Movable[PreferredRows.Num() - 1]].Bounds.Height() + RowGap);
				}
			}

			int32 NextRow = MIN_int32;
			for (int32 Row = 0; Row < Movable.Num(); ++Row)
			{
				const int32 Index = Movable[Row];
				FLayoutItem& Item = Items[Index];
				const int32 X = GridUp(Origin.X + Offsets[Item.Depth]);
				int32 Y = FMath::Max(NextRow, PreferredRows[Row]);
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
				Item.Planned = Next;
				Occupied.Emplace(Next, Next + Size);
				if (Next != Item.Bounds.Min)
				{
					Moves.Add(Item.Node, Next);
				}
				NextRow = GridUp(Y + Size.Y + RowGap);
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

	TOptional<FIntPoint> FindLabelPosition(FIntPoint Preferred, FIntPoint Size, TArray<FIntRect>& Occupied)
	{
		Preferred.X = GridUp(Preferred.X);
		Preferred.Y = GridUp(Preferred.Y);
		for (int32 Step = 0; Step < 7; ++Step)
		{
			const int32 Offset = ((Step + 1) / 2) * GridUp(Size.Y + LabelGap) * (Step % 2 ? 1 : -1);
			const FIntPoint Next(Preferred.X, Preferred.Y + Offset);
			const FIntRect Bounds(Next, Next + Size);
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
		FName Name;
		FIntPoint DeclarationPosition;
		TArray<FWire> Wires;
	};

	FString FirstTitleLine(const FString& Title)
	{
		int32 LineEnd = INDEX_NONE;
		return (Title.FindChar(TEXT('\n'), LineEnd) ? Title.Left(LineEnd) : Title).TrimStartAndEnd();
	}

	FName RouteName(const UEdGraphPin& Source, const TArray<UEdGraphPin*>& Targets, const TSet<FName>& ReservedNames)
	{
		const UMaterialExpression* Expression = GetExpression(Source.GetOwningNode());
		const FName Parameter = Expression->GetParameterName();
		FString Name;
		if (!Parameter.IsNone())
		{
			Name = Parameter.ToString();
		}
		else if (const UMaterialExpressionCustom* Custom = Cast<UMaterialExpressionCustom>(Expression))
		{
			Name = FirstTitleLine(Custom->Description);
			if (Name.IsEmpty() || Name == TEXT("Custom"))
			{
				Name.Reset();
				for (const UEdGraphPin* Target : Targets)
				{
					const FString InputName = Target->PinFriendlyName.IsEmpty()
						? Target->PinName.ToString() : Target->PinFriendlyName.ToString();
					if (!InputName.TrimStartAndEnd().IsEmpty() && InputName != TEXT("None"))
					{
						Name = InputName;
						break;
					}
				}
				if (Name.IsEmpty())
				{
					Name = TEXT("Result");
				}
			}
		}
		else
		{
			Name = FirstTitleLine(Source.GetOwningNode()->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
		}
		Name.RemoveFromStart(TEXT("Material Expression "));
		Name.TrimStartAndEndInline();
		if (Name.IsEmpty() || Name == TEXT("None"))
		{
			Name = TEXT("Signal");
		}
		FName UniqueName(*Name);
		for (int32 Suffix = 1; ReservedNames.Contains(UniqueName); ++Suffix)
		{
			UniqueName = FName(*FString::Printf(TEXT("%s_%d"), *Name, Suffix));
		}
		return UniqueName;
	}
}

UMaterialGraph& RebuildGraph(UMaterial& Material, UMaterialFunction* Function)
{
	if (!Material.MaterialGraph)
	{
		Material.MaterialGraph = CastChecked<UMaterialGraph>(FBlueprintEditorUtils::CreateNewGraph(&Material,
			NAME_None, UMaterialGraph::StaticClass(), UMaterialGraphSchema::StaticClass()));
	}
	UMaterialGraph& Graph = *Material.MaterialGraph;
	Graph.Material = &Material;
	Graph.MaterialFunction = Function;
	if (Function)
	{
		Material.GetExpressionCollection() = Function->GetExpressionCollection();
	}
	Graph.RebuildGraph();
	return Graph;
}

TArray<UMaterialGraph*> GetMaterialGraphs(UMaterialGraph& Root)
{
	TArray<UMaterialGraph*> Graphs{ &Root };
	for (int32 Index = 0; Index < Graphs.Num(); ++Index)
	{
		for (UEdGraph* Child : Graphs[Index]->SubGraphs)
		{
			if (UMaterialGraph* MaterialChild = Cast<UMaterialGraph>(Child))
			{
				Graphs.AddUnique(MaterialChild);
			}
		}
	}
	return Graphs;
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
		FLayoutItem& Item = Items.AddDefaulted_GetRef();
		Item.Node = Node;
		Item.Bounds = Bounds;
		Item.bFixed = bFixed;
		Item.Planned = Origin;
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
						AddDependency(Items, Index, *To, FMath::Max(0, Linked->SourceIndex));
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
					AddDependency(Items, *From, Index, 0);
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
	TMap<int32, int32> ColumnRightEdges;
	TSet<FName> ReservedNames;
	for (const UMaterialExpression* Expression : Graph.Material->GetExpressions())
	{
		if (const UMaterialExpressionNamedRerouteDeclaration* Declaration = Cast<UMaterialExpressionNamedRerouteDeclaration>(Expression))
		{
			ReservedNames.Add(Declaration->Name);
		}
	}
	TArray<UEdGraphNode*> Sources;
	for (UEdGraphNode* Node : Graph.Nodes)
	{
		if (Node)
		{
			const FIntPoint Origin = Position(*Node);
			const FIntRect Box(Origin, Origin + NodeSize(*Node, Editor));
			Bounds.Add(Node, Box);
			Occupied.Add(Box);
			if (Node == Graph.RootNode || IsOrdinaryExpression(GetExpression(Node)))
			{
				int32& RightEdge = ColumnRightEdges.FindOrAdd(Origin.X, Box.Max.X);
				RightEdge = FMath::Max(RightEdge, Box.Max.X);
			}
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
			if ((Type & (MCT_Float | MCT_Texture)) == 0)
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
				const int32 ColumnGapToTarget = To.Min.X - ColumnRightEdges.FindChecked(From.Min.X);
				if (ColumnGapToTarget <= ColumnGap + Grid
					&& Source->LinkedTo.Num() == 1 && To.Min.X > From.Min.X)
				{
					continue;
				}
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

			const FName Name = RouteName(*Source, Distant, ReservedNames);
			const FIntPoint Size = LabelSize(Name.ToString());
			const int32 OccupiedBefore = Occupied.Num();
			const TOptional<FIntPoint> DeclarationPosition = FindLabelPosition(
				{ From.Max.X + LabelGap, From.Min.Y }, Size, Occupied);
			if (!DeclarationPosition)
			{
				continue;
			}
			FWireGroup Group{ Source, Name, DeclarationPosition.GetValue(), {} };
			for (UEdGraphPin* Target : Distant)
			{
				const FIntRect& To = Bounds.FindChecked(Target->GetOwningNode());
				const TOptional<FIntPoint> Location = FindLabelPosition(
					{ To.Min.X - Size.X - LabelGap, To.Min.Y + FMath::Min(Target->SourceIndex, 8) * Grid }, Size, Occupied);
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
				ReservedNames.Add(Name);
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
		Declaration->Input.Connect(Group.Source->SourceIndex, GetExpression(Group.Source->GetOwningNode()));
		Declaration->SetEditableName(Group.Name.ToString());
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
			FExpressionInput* Input = FindInput(Graph, *Wire.Target);
			Wire.Target->GetOwningNode()->Modify();
			if (UMaterialExpression* Target = GetExpression(Wire.Target->GetOwningNode()))
			{
				Target->Modify();
			}
			Input->Connect(0, Usage);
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
