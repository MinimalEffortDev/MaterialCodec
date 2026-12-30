#include "MaterialCodecEditorLibrary.h"

#include "MaterialCodecGraphCleanup.h"
#include "Materials/Material.h"

int32 UMaterialCodecEditorLibrary::ArrangeMaterial(UMaterial* Material)
{
	if (!Material)
	{
		return 0;
	}
	UMaterialGraph& Graph = MaterialCodec::GraphCleanup::RebuildGraph(*Material);
	return MaterialCodec::GraphCleanup::Arrange(Graph, {});
}

int32 UMaterialCodecEditorLibrary::CleanupMaterial(UMaterial* Material)
{
	if (!Material)
	{
		return 0;
	}
	UMaterialGraph& Root = MaterialCodec::GraphCleanup::RebuildGraph(*Material);
	int32 Changes = 0;
	for (UMaterialGraph* Graph : MaterialCodec::GraphCleanup::GetMaterialGraphs(Root))
	{
		Changes += MaterialCodec::GraphCleanup::Arrange(*Graph, {});
		Changes += MaterialCodec::GraphCleanup::RerouteLongWires(*Graph, {});
	}
	return Changes;
}
