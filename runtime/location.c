/* capk location: the service with which an app goes on asking where the phone is when it is not on the screen
 * (capk_location_background in capk.h). Built in with LOCATION := 1 in the app's Makefile, which also puts the
 * class capk.Follow in the APK (tools/mkdex.c): its methods are these functions, which run on the main thread.
 * The work is in runtime/jni.c. */
#include "capk.h"
#include <jni.h>

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_##name

METHOD(jobject, Follow_onBind)(JNIEnv *env, jobject self, jobject intent)
{
    (void)env; (void)self; (void)intent;
    return NULL;
}
METHOD(jint, Follow_onStartCommand)(JNIEnv *env, jobject self, jobject intent, jint flags, jint id)
{
    (void)intent; (void)flags; (void)id;
    capk__location_service(env, self);
    return 2;           /* START_NOT_STICKY: started again from the background, it would not hear the GPS */
}
