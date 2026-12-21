/* capk record: what Android calls in an app that records sound on in the background
 * (capk_record_background in capk.h). Built in with RECORD := 1 in the app's Makefile, which also puts the
 * class capk.Record in the APK (tools/mkdex.c): a service, whose methods are these functions, on the main
 * thread. The work is in runtime/jni.c. */
#include "capk.h"
#include <jni.h>

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_Record_##name

METHOD(jobject, onBind)(JNIEnv *env, jobject self, jobject intent)
{
    (void)env; (void)self; (void)intent;
    return NULL;
}
METHOD(jint, onStartCommand)(JNIEnv *env, jobject self, jobject intent, jint flags, jint id)
{
    (void)intent; (void)flags; (void)id;
    capk__record_service(env, self);
    return 2;           /* START_NOT_STICKY: started again from the background, it would hear nothing */
}
