#pragma once
#include <stdint.h>
typedef struct AConfiguration AConfiguration;
struct AAssetManager;
#define ACONFIGURATION_DENSITY_DEFAULT 0
#define ACONFIGURATION_DENSITY_ANY 0xfffe
#define ACONFIGURATION_DENSITY_NONE 0xffff
AConfiguration *AConfiguration_new(void);
void AConfiguration_delete(AConfiguration *config);
void AConfiguration_fromAssetManager(AConfiguration *config, struct AAssetManager *assetManager);
int32_t AConfiguration_getDensity(AConfiguration *config);
