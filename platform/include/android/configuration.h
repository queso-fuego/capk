#ifndef _CAPK_ANDROID_CONFIGURATION_H
#define _CAPK_ANDROID_CONFIGURATION_H
#include <stdint.h>
#include <android/asset_manager.h>
typedef struct AConfiguration AConfiguration;
enum { ACONFIGURATION_ORIENTATION_ANY = 0, ACONFIGURATION_ORIENTATION_PORT = 1,
       ACONFIGURATION_ORIENTATION_LAND = 2 };
enum { ACONFIGURATION_DENSITY_DEFAULT = 0, ACONFIGURATION_DENSITY_LOW = 120,
       ACONFIGURATION_DENSITY_MEDIUM = 160, ACONFIGURATION_DENSITY_HIGH = 240,
       ACONFIGURATION_DENSITY_XHIGH = 320, ACONFIGURATION_DENSITY_XXHIGH = 480,
       ACONFIGURATION_DENSITY_XXXHIGH = 640, ACONFIGURATION_DENSITY_ANY = 0xfffe,
       ACONFIGURATION_DENSITY_NONE = 0xffff };
AConfiguration *AConfiguration_new(void);
void AConfiguration_delete(AConfiguration *c);
void AConfiguration_fromAssetManager(AConfiguration *c, AAssetManager *am);
int32_t AConfiguration_getDensity(AConfiguration *c);
int32_t AConfiguration_getOrientation(AConfiguration *c);
int32_t AConfiguration_getScreenWidthDp(AConfiguration *c);
int32_t AConfiguration_getScreenHeightDp(AConfiguration *c);
int32_t AConfiguration_getSdkVersion(AConfiguration *c);
#endif
