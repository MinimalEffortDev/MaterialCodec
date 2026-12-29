#include "MaterialCodecProperties.h"

#include "Engine/Texture.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/PackageName.h"
#include "UObject/UnrealType.h"

namespace MaterialCodec
{
namespace
{
	constexpr double MaxExactJsonInteger = 9007199254740991.0;

	bool IsComponentStruct(const UScriptStruct* Type)
	{
		return Type == TBaseStructure<FLinearColor>::Get() || Type == TBaseStructure<FColor>::Get()
			|| Type == TBaseStructure<FVector2D>::Get() || Type == TBaseStructure<FVector>::Get()
			|| Type == TBaseStructure<FVector4>::Get();
	}

	bool IsAssetType(const UClass* Class)
	{
		return Class->IsChildOf(UTexture::StaticClass()) || Class->IsChildOf(UMaterialFunctionInterface::StaticClass())
			|| Class->IsChildOf(UMaterialParameterCollection::StaticClass());
	}

	bool IsEditable(const FProperty& Property)
	{
		return Property.ArrayDim == 1
			&& Property.HasAnyPropertyFlags(CPF_Edit)
			&& !Property.HasAnyPropertyFlags(CPF_EditConst | CPF_Transient | CPF_Deprecated | CPF_InstancedReference);
	}

	bool IsSupported(const FProperty& Property)
	{
		if (const FStructProperty* Struct = CastField<FStructProperty>(&Property))
		{
			return IsComponentStruct(Struct->Struct);
		}
		if (const FObjectProperty* Object = CastField<FObjectProperty>(&Property))
		{
			return IsAssetType(Object->PropertyClass);
		}
		return Property.IsA<FNumericProperty>() || Property.IsA<FBoolProperty>() || Property.IsA<FEnumProperty>()
			|| Property.IsA<FNameProperty>() || Property.IsA<FStrProperty>();
	}

	TSharedPtr<FJsonValue> WriteValue(const FProperty& Property, const void* Address)
	{
		if (const FEnumProperty* Enum = CastField<FEnumProperty>(&Property))
		{
			const int64 Number = Enum->GetUnderlyingProperty()->GetSignedIntPropertyValue(Address);
			return MakeShared<FJsonValueString>(Enum->GetEnum()->GetNameStringByValue(Number));
		}
		if (const FNumericProperty* Numeric = CastField<FNumericProperty>(&Property))
		{
			if (const UEnum* Enum = Numeric->GetIntPropertyEnum())
			{
				return MakeShared<FJsonValueString>(Enum->GetNameStringByValue(Numeric->GetSignedIntPropertyValue(Address)));
			}
			const double Number = Numeric->IsFloatingPoint() ? Numeric->GetFloatingPointPropertyValue(Address)
				: static_cast<double>(Numeric->GetSignedIntPropertyValue(Address));
			if (FMath::IsFinite(Number) && (Numeric->IsFloatingPoint() || FMath::Abs(Number) <= MaxExactJsonInteger))
			{
				return MakeShared<FJsonValueNumber>(Number);
			}
			return nullptr;
		}
		if (const FBoolProperty* Bool = CastField<FBoolProperty>(&Property))
		{
			return MakeShared<FJsonValueBoolean>(Bool->GetPropertyValue(Address));
		}
		if (const FNameProperty* Name = CastField<FNameProperty>(&Property))
		{
			return MakeShared<FJsonValueString>(Name->GetPropertyValue(Address).ToString());
		}
		if (const FStrProperty* String = CastField<FStrProperty>(&Property))
		{
			return MakeShared<FJsonValueString>(String->GetPropertyValue(Address));
		}
		if (const FStructProperty* Struct = CastField<FStructProperty>(&Property))
		{
			return WriteComponents(Struct->Struct, Address);
		}
		if (const FObjectProperty* Object = CastField<FObjectProperty>(&Property))
		{
			const UObject* Asset = Object->GetObjectPropertyValue(Address);
			if (!Asset)
			{
				return MakeShared<FJsonValueNull>();
			}
			return MakeShared<FJsonValueString>(Asset->GetPathName());
		}
		return nullptr;
	}

	bool ReadEnum(const UEnum& Enum, const FNumericProperty& Numeric, void* Address, const FJsonValue& Value)
	{
		FString Name;
		if (Value.Type != EJson::String || !Value.TryGetString(Name))
		{
			return false;
		}
		const int32 Index = Enum.GetIndexByNameString(Name);
		if (Index == INDEX_NONE || Name.EndsWith(TEXT("_MAX")) || Name.EndsWith(TEXT("_DEPRECATED")))
		{
			return false;
		}
		Numeric.SetIntPropertyValue(Address, Enum.GetValueByIndex(Index));
		return true;
	}

	bool ReadValue(const FProperty& Property, void* Address, const TSharedPtr<FJsonValue>& Value)
	{
		if (!Value)
		{
			return false;
		}
		if (const FEnumProperty* Enum = CastField<FEnumProperty>(&Property))
		{
			return ReadEnum(*Enum->GetEnum(), *Enum->GetUnderlyingProperty(), Address, *Value);
		}
		if (const FNumericProperty* Numeric = CastField<FNumericProperty>(&Property))
		{
			if (const UEnum* Enum = Numeric->GetIntPropertyEnum())
			{
				return ReadEnum(*Enum, *Numeric, Address, *Value);
			}
			double Number;
			if (Value->Type != EJson::Number || !Value->TryGetNumber(Number) || !FMath::IsFinite(Number))
			{
				return false;
			}
			if (Numeric->IsFloatingPoint())
			{
				if (Numeric->IsA<FFloatProperty>() && FMath::Abs(Number) > MAX_flt)
				{
					return false;
				}
				Numeric->SetFloatingPointPropertyValue(Address, Number);
				return true;
			}
			if (FMath::Abs(Number) > MaxExactJsonInteger || FMath::TruncToDouble(Number) != Number
				|| !Numeric->CanHoldValue(static_cast<int64>(Number)))
			{
				return false;
			}
			Numeric->SetIntPropertyValue(Address, static_cast<int64>(Number));
			return true;
		}
		if (const FBoolProperty* Bool = CastField<FBoolProperty>(&Property))
		{
			bool Flag;
			if (Value->Type != EJson::Boolean || !Value->TryGetBool(Flag))
			{
				return false;
			}
			Bool->SetPropertyValue(Address, Flag);
			return true;
		}
		if (const FStructProperty* Struct = CastField<FStructProperty>(&Property))
		{
			return ReadComponents(Struct->Struct, Address, Value);
		}
		if (const FObjectProperty* Object = CastField<FObjectProperty>(&Property))
		{
			if (Value->IsNull())
			{
				Object->SetObjectPropertyValue(Address, nullptr);
				return true;
			}
			FString Path;
			if (Value->Type != EJson::String || !Value->TryGetString(Path) || !FPackageName::IsValidObjectPath(Path))
			{
				return false;
			}
			UObject* Asset = FSoftObjectPath(Path).TryLoad();
			if (!Asset || !Asset->IsAsset() || !Asset->IsA(Object->PropertyClass))
			{
				return false;
			}
			Object->SetObjectPropertyValue(Address, Asset);
			return true;
		}
		FString Text;
		if (Value->Type != EJson::String || !Value->TryGetString(Text))
		{
			return false;
		}
		if (const FNameProperty* Name = CastField<FNameProperty>(&Property))
		{
			if (Text.Len() >= NAME_SIZE)
			{
				return false;
			}
			Name->SetPropertyValue(Address, FName(*Text));
			return true;
		}
		if (const FStrProperty* String = CastField<FStrProperty>(&Property))
		{
			String->SetPropertyValue(Address, Text);
			return true;
		}
		return false;
	}
}

bool ReadInt(const TSharedPtr<FJsonValue>& Value, int32& Number)
{
	double Raw;
	if (!Value || Value->Type != EJson::Number || !Value->TryGetNumber(Raw)
		|| !FMath::IsFinite(Raw) || Raw < MIN_int32 || Raw > MAX_int32 || FMath::TruncToDouble(Raw) != Raw)
	{
		return false;
	}
	Number = static_cast<int32>(Raw);
	return true;
}

TSharedPtr<FJsonValue> WriteComponents(const UScriptStruct* Type, const void* Address)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	for (TFieldIterator<FProperty> It(Type); It; ++It)
	{
		TSharedPtr<FJsonValue> Value = WriteValue(**It, It->ContainerPtrToValuePtr<void>(Address));
		if (!Value)
		{
			return nullptr;
		}
		Json->SetField(It->GetName(), Value);
	}
	return MakeShared<FJsonValueObject>(Json);
}

bool ReadComponents(const UScriptStruct* Type, void* Address, const TSharedPtr<FJsonValue>& Value)
{
	const TSharedPtr<FJsonObject>* Fields = nullptr;
	if (!Value || !Value->TryGetObject(Fields))
	{
		return false;
	}
	int32 Count = 0;
	for (TFieldIterator<FProperty> It(Type); It; ++It)
	{
		if (!ReadValue(**It, It->ContainerPtrToValuePtr<void>(Address), (*Fields)->TryGetField(It->GetName())))
		{
			return false;
		}
		++Count;
	}
	return Count == (*Fields)->Values.Num();
}

TSharedPtr<FJsonObject> WriteProperties(const UObject& Object, FString& Error)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	for (TFieldIterator<FProperty> It(Object.GetClass()); It; ++It)
	{
		if (IsEditable(**It) && IsSupported(**It))
		{
			TSharedPtr<FJsonValue> Value = WriteValue(**It, It->ContainerPtrToValuePtr<void>(&Object));
			if (!Value)
			{
				Error = FString::Printf(TEXT("Cannot encode property '%s'."), *It->GetName());
				return nullptr;
			}
			Json->SetField(It->GetName(), Value);
		}
	}
	return Json;
}

bool ReadProperties(UObject& Object, const FJsonObject& Properties, FString& Error)
{
	for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Properties.Values)
	{
		const FProperty* Property = Field.Key.Len() < NAME_SIZE
			? Object.GetClass()->FindPropertyByName(FName(*Field.Key, FNAME_Find)) : nullptr;
		if (!Property || !IsEditable(*Property) || !IsSupported(*Property))
		{
			Error = FString::Printf(TEXT("Unknown or unsupported property '%s'."), *Field.Key);
			return false;
		}
		if (!ReadValue(*Property, Property->ContainerPtrToValuePtr<void>(&Object), Field.Value))
		{
			Error = FString::Printf(TEXT("Invalid value or unresolved asset for '%s'."), *Field.Key);
			return false;
		}
	}
	return true;
}
}
