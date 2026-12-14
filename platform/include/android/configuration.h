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

/* the values below match Android's resource configuration (ResTable_config) */
enum { ACONFIGURATION_TOUCHSCREEN_ANY = 0, ACONFIGURATION_TOUCHSCREEN_NOTOUCH = 1,
       ACONFIGURATION_TOUCHSCREEN_STYLUS = 2, ACONFIGURATION_TOUCHSCREEN_FINGER = 3 };
enum { ACONFIGURATION_KEYBOARD_ANY = 0, ACONFIGURATION_KEYBOARD_NOKEYS = 1,
       ACONFIGURATION_KEYBOARD_QWERTY = 2, ACONFIGURATION_KEYBOARD_12KEY = 3 };
enum { ACONFIGURATION_KEYSHIDDEN_ANY = 0, ACONFIGURATION_KEYSHIDDEN_NO = 1,
       ACONFIGURATION_KEYSHIDDEN_YES = 2, ACONFIGURATION_KEYSHIDDEN_SOFT = 3 };
enum { ACONFIGURATION_NAVIGATION_ANY = 0, ACONFIGURATION_NAVIGATION_NONAV = 1,
       ACONFIGURATION_NAVIGATION_DPAD = 2, ACONFIGURATION_NAVIGATION_TRACKBALL = 3,
       ACONFIGURATION_NAVIGATION_WHEEL = 4 };
enum { ACONFIGURATION_SCREENSIZE_ANY = 0, ACONFIGURATION_SCREENSIZE_SMALL = 1,
       ACONFIGURATION_SCREENSIZE_NORMAL = 2, ACONFIGURATION_SCREENSIZE_LARGE = 3,
       ACONFIGURATION_SCREENSIZE_XLARGE = 4 };
enum { ACONFIGURATION_SCREENLONG_ANY = 0, ACONFIGURATION_SCREENLONG_NO = 1,
       ACONFIGURATION_SCREENLONG_YES = 2 };
enum { ACONFIGURATION_UI_MODE_TYPE_ANY = 0, ACONFIGURATION_UI_MODE_TYPE_NORMAL = 1,
       ACONFIGURATION_UI_MODE_TYPE_DESK = 2, ACONFIGURATION_UI_MODE_TYPE_CAR = 3,
       ACONFIGURATION_UI_MODE_TYPE_TELEVISION = 4, ACONFIGURATION_UI_MODE_TYPE_APPLIANCE = 5,
       ACONFIGURATION_UI_MODE_TYPE_WATCH = 6, ACONFIGURATION_UI_MODE_TYPE_VR_HEADSET = 7 };
enum { ACONFIGURATION_UI_MODE_NIGHT_ANY = 0, ACONFIGURATION_UI_MODE_NIGHT_NO = 1,
       ACONFIGURATION_UI_MODE_NIGHT_YES = 2 };
enum { ACONFIGURATION_LAYOUTDIR_ANY = 0, ACONFIGURATION_LAYOUTDIR_LTR = 1,
       ACONFIGURATION_LAYOUTDIR_RTL = 2 };
/* two letters each, not NUL-terminated: "en" and "US"; zeros if not set */
void AConfiguration_getLanguage(AConfiguration *c, char *out);
void AConfiguration_getCountry(AConfiguration *c, char *out);
int32_t AConfiguration_getTouchscreen(AConfiguration *c);
int32_t AConfiguration_getKeyboard(AConfiguration *c);
int32_t AConfiguration_getKeysHidden(AConfiguration *c);
int32_t AConfiguration_getNavigation(AConfiguration *c);
int32_t AConfiguration_getScreenSize(AConfiguration *c);
int32_t AConfiguration_getScreenLong(AConfiguration *c);
int32_t AConfiguration_getSmallestScreenWidthDp(AConfiguration *c);
int32_t AConfiguration_getUiModeType(AConfiguration *c);
int32_t AConfiguration_getUiModeNight(AConfiguration *c);
int32_t AConfiguration_getLayoutDirection(AConfiguration *c);
#endif
