/* capk stay: what Android calls in an app that goes on in the background (capk_background in capk.h). Built
 * in with STAY := 1 in the app's Makefile, which also puts the class capk.Stay in the APK (tools/mkdex.c): a
 * service, whose methods are these functions, on the main thread. The work is in runtime/jni.c. */
#include "service.h"

CAPK_SERVICE(Stay, capk__stay_service)
