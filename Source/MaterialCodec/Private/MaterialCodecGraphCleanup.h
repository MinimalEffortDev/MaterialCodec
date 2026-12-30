#pragma once

#include "CoreMinimal.h"

class UEdGraphNode;
class UMaterial;
class UMaterialFunction;
class UMaterialGraph;

namespace MaterialCodec::GraphCleanup
{
	UMaterialGraph& RebuildGraph(UMaterial& Material, UMaterialFunction* Function = nullptr);
	TArray<UMaterialGraph*> GetMaterialGraphs(UMaterialGraph& Root);
	int32 Arrange(UMaterialGraph& Graph, const TSet<UEdGraphNode*>& Selection);
	int32 RerouteLongWires(UMaterialGraph& Graph, const TSet<UEdGraphNode*>& Selection);
	void RegisterMenus();
}
