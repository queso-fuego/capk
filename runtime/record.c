/* capk record: what Android calls in an app that records sound on in the background
 * (capk_record_background in capk.h). Built in with RECORD := 1 in the app's Makefile, which also puts the
 * class capk.Record in the APK (tools/mkdex.c): a service, whose methods are these functions, on the main
 * thread. The work is in runtime/jni.c. */
#include "service.h"

CAPK_SERVICE(Record, capk__record_service)
