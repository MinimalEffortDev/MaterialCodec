#pragma once

#include "CoreMinimal.h"

class UMaterial;

namespace MaterialCodec
{
	constexpr int32 MaxDocumentBytes = 16 * 1024 * 1024;

	bool Export(UMaterial& Material, FString& Json, FString& Error);
	UMaterial* Decode(const FString& Json, FString& Error);
	UMaterial* CreateAsset(UMaterial& Decoded, const FString& ObjectPath, FString& Error);
}
