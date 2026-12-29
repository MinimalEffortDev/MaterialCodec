#pragma once

#include "Commandlets/Commandlet.h"
#include "MaterialCodecCommandlet.generated.h"

UCLASS()
class UMaterialCodecCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	UMaterialCodecCommandlet();

	virtual int32 Main(const FString& Params) override;
};
