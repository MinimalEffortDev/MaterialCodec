#pragma once

#include "CoreMinimal.h"

class UEdGraphNode;
class UMaterialGraph;

namespace MaterialCodec::GraphCleanup
{
	int32 Arrange(UMaterialGraph& Graph, const TSet<UEdGraphNode*>& Selection);
	int32 RerouteLongWires(UMaterialGraph& Graph, const TSet<UEdGraphNode*>& Selection);
	void RegisterMenus();
}
