#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "MaterialCodecEditorLibrary.generated.h"

class UMaterial;

UCLASS()
class UMaterialCodecEditorLibrary final : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** Arrange material nodes before saving. Returns the number of moved nodes. */
	UFUNCTION(BlueprintCallable, Category = "Material Codec")
	static int32 ArrangeMaterial(UMaterial* Material);

	/** Arrange nodes and reroute long wires throughout the material. Returns the number of moves and rerouted wires. */
	UFUNCTION(BlueprintCallable, Category = "Material Codec")
	static int32 CleanupMaterial(UMaterial* Material);
};
