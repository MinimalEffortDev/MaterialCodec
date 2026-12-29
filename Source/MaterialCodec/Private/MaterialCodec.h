#pragma once

#include "CoreMinimal.h"

class UMaterialInterface;

namespace MaterialCodec
{
	constexpr int32 MaxDocumentBytes = 16 * 1024 * 1024;

	bool Export(UMaterialInterface& Material, FString& Json, FString& Error);
	UMaterialInterface* Decode(const FString& Json, FString& Error);
	UMaterialInterface* CreateAsset(UMaterialInterface& Decoded, const FString& ObjectPath, FString& Error);
}
