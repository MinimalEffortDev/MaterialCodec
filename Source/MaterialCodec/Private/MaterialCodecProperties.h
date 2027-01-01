#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace MaterialCodec
{
	bool IsEncodedProperty(const FProperty& Property);
	bool ReadInt(const TSharedPtr<FJsonValue>& Value, int32& Number);
	TSharedPtr<FJsonObject> WriteProperties(const UObject& Object, FString& Error);
	bool ReadProperties(UObject& Object, const FJsonObject& Properties, FString& Error);
	TSharedPtr<FJsonValue> WriteComponents(const UScriptStruct* Type, const void* Address);
	bool ReadComponents(const UScriptStruct* Type, void* Address, const TSharedPtr<FJsonValue>& Value);
}
