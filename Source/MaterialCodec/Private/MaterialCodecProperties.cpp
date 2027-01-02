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
		static const TSet<FName> StructuredTypes
		{
			TEXT("CustomInput"), TEXT("CustomOutput"), TEXT("CustomDefine"), TEXT("ParameterChannelNames"),
			TEXT("MaterialOverrideNanite"), TEXT("DisplacementScaling"), TEXT("DisplacementFadeRange"),
			TEXT("LightmassMaterialInterfaceSettings"), TEXT("ParameterGroupData"), TEXT("Guid"),
			TEXT("MaterialInstanceBasePropertyOverrides"), TEXT("MaterialParameterInfo"), TEXT("ScalarParameterAtlasInstanceData"),
			TEXT("ScalarParameterValue"), TEXT("VectorParameterValue"), TEXT("DoubleVectorParameterValue"),
			TEXT("TextureParameterValue"), TEXT("TextureCollectionParameterValue"), TEXT("ParameterCollectionParameterValue"),
			TEXT("RuntimeVirtualTextureParameterValue"), TEXT("SparseVolumeTextureParameterValue"),
			TEXT("FontParameterValue"), TEXT("ToonProfileParameterValue"), TEXT("UserSceneTextureOverride"),
			TEXT("StaticParameterSet"), TEXT("StaticParameterSetRuntimeData"), TEXT("StaticParameterSetEditorOnlyData"),
			TEXT("StaticSwitchParameter"), TEXT("StaticComponentMaskParameter"), TEXT("StaticTerrainLayerWeightParameter"),
			TEXT("MaterialLayersFunctions"), TEXT("MaterialLayersFunctionsRuntimeData"), TEXT("MaterialLayersFunctionsEditorOnlyData")
		};
		return StructuredTypes.Contains(Type->GetFName())
			|| Type == TBaseStructure<FLinearColor>::Get() || Type == TBaseStructure<FColor>::Get()
			|| Type == TBaseStructure<FVector2D>::Get() || Type == TBaseStructure<FVector>::Get()
			|| Type == TBaseStructure<FVector4>::Get() || Type == TVariantStructure<FVector4d>::Get()
			|| Type == TVariantStructure<FVector4f>::Get();
	}

	bool IsAssetType(const UClass* Class)
	{
		static const TSet<FName> AssetTypes
		{
			TEXT("MaterialInterface"), TEXT("PhysicalMaterial"), TEXT("PhysicalMaterialMask"), TEXT("SubsurfaceProfile"),
			TEXT("SpecularProfile"), TEXT("ToonProfile"), TEXT("Font"), TEXT("RuntimeVirtualTexture"),
			TEXT("SparseVolumeTexture"), TEXT("TextureCollection"), TEXT("CurveLinearColor"), TEXT("CurveLinearColorAtlas")
		};
		return Class->IsChildOf(UTexture::StaticClass()) || Class->IsChildOf(UMaterialFunctionInterface::StaticClass())
			|| Class->IsChildOf(UMaterialParameterCollection::StaticClass()) || AssetTypes.Contains(Class->GetFName());
	}

	bool IsEditable(const FProperty& Property)
	{
		return Property.ArrayDim == 1
			&& Property.HasAnyPropertyFlags(CPF_Edit)
			&& !Property.HasAnyPropertyFlags(CPF_EditConst | CPF_Transient | CPF_Deprecated | CPF_InstancedReference);
	}

	bool IsSupported(const FProperty& Property)
	{
		if (const FArrayProperty* Array = CastField<FArrayProperty>(&Property))
		{
			return IsSupported(*Array->Inner);
		}
		if (const FStructProperty* Struct = CastField<FStructProperty>(&Property))
		{
			return IsComponentStruct(Struct->Struct);
		}
		if (const FObjectProperty* Object = CastField<FObjectProperty>(&Property))
		{
			return IsAssetType(Object->PropertyClass);
		}
		if (const FSoftObjectProperty* Object = CastField<FSoftObjectProperty>(&Property))
		{
			return IsAssetType(Object->PropertyClass);
		}
		return Property.IsA<FNumericProperty>() || Property.IsA<FBoolProperty>() || Property.IsA<FEnumProperty>()
			|| Property.IsA<FNameProperty>() || Property.IsA<FStrProperty>() || Property.IsA<FTextProperty>();
	}

	TSharedPtr<FJsonValue> WriteValue(const FProperty& Property, const void* Address)
	{
		if (const FArrayProperty* Array = CastField<FArrayProperty>(&Property))
		{
			FScriptArrayHelper Helper(Array, Address);
			if (Helper.Num() > MaxItems)
			{
				return nullptr;
			}
			TArray<TSharedPtr<FJsonValue>> Values;
			Values.Reserve(Helper.Num());
			for (int32 Index = 0; Index < Helper.Num(); ++Index)
			{
				TSharedPtr<FJsonValue> Value = WriteValue(*Array->Inner, Helper.GetRawPtr(Index));
				if (!Value)
				{
					return nullptr;
				}
				Values.Add(MoveTemp(Value));
			}
			return MakeShared<FJsonValueArray>(MoveTemp(Values));
		}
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
				: Numeric->CanHoldValue(int64(-1)) ? static_cast<double>(Numeric->GetSignedIntPropertyValue(Address))
				: static_cast<double>(Numeric->GetUnsignedIntPropertyValue(Address));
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
		if (const FTextProperty* Text = CastField<FTextProperty>(&Property))
		{
			FString Buffer;
			FTextStringHelper::WriteToBuffer(Buffer, Text->GetPropertyValue(Address));
			return MakeShared<FJsonValueString>(Buffer);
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
		if (const FSoftObjectProperty* Object = CastField<FSoftObjectProperty>(&Property))
		{
			const FSoftObjectPtr Asset = Object->GetPropertyValue(Address);
			if (Asset.IsNull())
			{
				return MakeShared<FJsonValueNull>();
			}
			return MakeShared<FJsonValueString>(Asset.ToSoftObjectPath().ToString());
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
		if (const FArrayProperty* Array = CastField<FArrayProperty>(&Property))
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (!Value->TryGetArray(Values) || Values->Num() > MaxItems)
			{
				return false;
			}
			FScriptArrayHelper Helper(Array, Address);
			Helper.EmptyAndAddValues(Values->Num());
			for (int32 Index = 0; Index < Values->Num(); ++Index)
			{
				if (!ReadValue(*Array->Inner, Helper.GetRawPtr(Index), (*Values)[Index]))
				{
					return false;
				}
			}
			return true;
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
		if (const FSoftObjectProperty* Object = CastField<FSoftObjectProperty>(&Property))
		{
			FString Path;
			if (!Value->IsNull() && (Value->Type != EJson::String || !Value->TryGetString(Path)
				|| !FPackageName::IsValidObjectPath(Path)))
			{
				return false;
			}
			const FSoftObjectPtr Asset{FSoftObjectPath(Path)};
			if (!Asset.IsNull())
			{
				const UObject* Resolved = Asset.LoadSynchronous();
				if (!Resolved || !Resolved->IsAsset() || !Resolved->IsA(Object->PropertyClass))
				{
					return false;
				}
			}
			Object->SetPropertyValue(Address, Asset);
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
		if (const FTextProperty* TextProperty = CastField<FTextProperty>(&Property))
		{
			FText Localized;
			if (!FTextStringHelper::ReadFromBuffer(*Text, Localized))
			{
				Localized = FText::FromString(Text);
			}
			TextProperty->SetPropertyValue(Address, Localized);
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
		if (It->ArrayDim != 1 || It->HasAnyPropertyFlags(CPF_Deprecated | CPF_Transient) || !IsSupported(**It))
		{
			continue;
		}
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
	for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : (*Fields)->Values)
	{
		const FProperty* Property = Field.Key.Len() < NAME_SIZE
			? Type->FindPropertyByName(FName(*Field.Key, FNAME_Find)) : nullptr;
		if (!Property || Property->ArrayDim != 1 || Property->HasAnyPropertyFlags(CPF_Deprecated | CPF_Transient)
			|| !IsSupported(*Property) || !ReadValue(*Property, Property->ContainerPtrToValuePtr<void>(Address), Field.Value))
		{
			return false;
		}
	}
	return true;
}

bool IsEncodedProperty(const FProperty& Property)
{
	return IsEditable(Property) && IsSupported(Property);
}

TSharedPtr<FJsonObject> WriteProperties(const UObject& Object, FString& Error)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	for (TFieldIterator<FProperty> It(Object.GetClass()); It; ++It)
	{
		if (IsEncodedProperty(**It))
		{
			TSharedPtr<FJsonValue> Value = WriteValue(**It, It->ContainerPtrToValuePtr<void>(&Object));
			if (!Value)
			{
				const FArrayProperty* Array = CastField<FArrayProperty>(*It);
				const int32 Count = Array ? FScriptArrayHelper(Array, It->ContainerPtrToValuePtr<void>(&Object)).Num() : 0;
				Error = Count > MaxItems
					? FString::Printf(TEXT("Property '%s' has %d items. At most %d can be exported."), *It->GetName(), Count, MaxItems)
					: FString::Printf(TEXT("Cannot encode property '%s'."), *It->GetName());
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
		if (!Property || !IsEncodedProperty(*Property))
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
