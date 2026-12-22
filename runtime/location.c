/* capk location: the service with which an app goes on asking where the phone is when it is not on the screen
 * (capk_location_background in capk.h). Built in with LOCATION := 1 in the app's Makefile, which also puts the
 * class capk.Follow in the APK (tools/mkdex.c): its methods are these functions, which run on the main thread.
 * The work is in runtime/jni.c. */
#include "service.h"

CAPK_SERVICE(Follow, capk__location_service)
