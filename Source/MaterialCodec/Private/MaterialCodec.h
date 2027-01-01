#pragma once

#include "CoreMinimal.h"

class UObject;
class UMaterial;

namespace MaterialCodec
{
	constexpr int32 MaxDocumentBytes = 16 * 1024 * 1024;

	bool Export(UObject& Material, FString& Json, FString& Error, const FString* DocumentName = nullptr);
	UObject* Decode(const FString& Json, FString& Error);
	UObject* CreateAsset(UObject& Decoded, const FString& ObjectPath, FString& Error);
	void CopyOutputConstants(UMaterial& Target, UMaterial& Source);
}
