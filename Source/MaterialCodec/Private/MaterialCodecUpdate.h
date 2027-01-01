#pragma once

#include "CoreMinimal.h"

namespace MaterialCodec
{
	enum class EUpdateMode : uint8
	{
		Preview,
		Apply,
		ApplyWithUndo
	};

	struct FAssetChanges
	{
		TArray<FString> Entries;

		bool IsEmpty() const { return Entries.IsEmpty(); }
		FString ToString() const;
	};

	extern const TCHAR UpdateTransactionContext[];

	/** Export editable JSON with the information needed to detect intervening changes. */
	bool ExportForUpdate(UObject& Asset, FString& OutJson, FString& OutError);

	/** Update the selected asset after validating the document and compiling an isolated copy. */
	bool UpdateAsset(UObject& Asset, const FString& Json, EUpdateMode Mode, FAssetChanges& OutChanges, FString& OutError);

	/** Refresh derived material data after applying or undoing a change. */
	void RefreshUpdatedAsset(UObject& Asset);
}

