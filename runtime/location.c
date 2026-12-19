/* capk location: what Android calls in an app that asks where the phone is (capk_location_start in
 * capk.h). Built in with LOCATION := 1 in the app's Makefile, which also puts the classes capk.Place,
 * capk.Sky and capk.Follow in the APK (tools/mkdex.c): their methods are these functions, which run on
 * the main thread. The work is in runtime/jni.c. */
#include "capk.h"
#include <jni.h>

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_##name

METHOD(void, Place_onLocationChanged)(JNIEnv *env, jobject self, jobject location)
{
    (void)self;
    capk__location_place(env, location);
}
/* the phone's location setting; the provider is the GPS, the only one asked for */
METHOD(void, Place_onProviderEnabled)(JNIEnv *env, jobject self, jstring provider)
{
    (void)env; (void)self; (void)provider;
    capk__location_on(1);
}
METHOD(void, Place_onProviderDisabled)(JNIEnv *env, jobject self, jstring provider)
{
    (void)env; (void)self; (void)provider;
    capk__location_on(0);
}

METHOD(void, Sky_onSatelliteStatusChanged)(JNIEnv *env, jobject self, jobject status)
{
    (void)self;
    capk__location_sky(env, status);
}

/* the service */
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
